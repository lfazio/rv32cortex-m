/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vec-vtype.S - code that did not set vtype, reached under another one,
 * against Spike.
 *
 * probe-march: rv32imac_zicsr_zve32x
 * probe-models: spike
 * probe-spike-isa: rv32imac_zicsr_zve32x_zvl128b
 * probe-max-insn: 4000000
 * probe-regs: s1 s3 s4 s5 a1
 *
 * A translated block that begins after its vsetvli is lowered for the
 * vtype it was translated under, behind a guard (rv_ir_vec_guess). Each
 * routine below is one such block, or several: called often enough to be
 * translated and chained, then again under everything the guard assumes
 * -- another SEW, another LMUL, vill, vstart not 0, VS off -- and then
 * as it was first called. A guard that is missing, or that leaves at the
 * wrong instruction, computes something else, or traps elsewhere.
 *
 *   s1  how many calls trapped
 *   s3  mcause, the instruction and how far into its routine, mixed
 *   s4  mstatus.VS, every register, vl and vstart after each call, mixed
 *   s5  the scalar instructions of the routines, which must each have
 *       run once a call, whatever the vector ones did
 *   a1  set once every call has been made
 */
    .option norvc
    .section .text.init
    .globl rvtest_entry_point
rvtest_entry_point:
    la   t0, mtrap
    csrw mtvec, t0
    li   t0, (1 << 9)           /* mstatus.VS Initial: Spike resets it Off */
    csrs mstatus, t0
    li   s1, 0
    li   s3, 0
    li   s4, 0
    li   s5, 0
    li   a1, 0
    li   a3, 3
    la   t0, pattern
    vsetvli t1, zero, e8, m8, ta, ma
    vle8.v v0, (t0)
    vle8.v v8, (t0)
    vle8.v v16, (t0)
    vle8.v v24, (t0)

/* acc = (rotl(acc, 5) ^ x) * an odd constant: not linear over XOR. */
.macro MIX acc, x
    slli t3, \acc, 5
    srli \acc, \acc, 27
    or   \acc, \acc, t3
    xor  \acc, \acc, \x
    li   t3, 0x9E3779B1
    mul  \acc, \acc, t3
.endm

/* n calls of routine f under vtype vt with avl, and before each what
 * `pre` says. */
.macro CALLS f, n, avl, vt, pre:vararg
    li   s7, \n
9:  li   t1, \avl
    vsetvli t1, t1, \vt, tu, mu
    \pre
    la   s6, \f
    jalr ra, s6
    jal  ra, fold
    addi s7, s7, -1
    bnez s7, 9b
.endm

/* VS Initial, so that what makes it Dirty is the routine. */
.macro INITIAL
    csrc mstatus, s8
    csrs mstatus, s9
.endm

/* Everything a routine's guard assumes, one after another. */
.macro ROUTINE f
    CALLS \f, 24, 99, "e32, m1", nop
    CALLS \f, 3, 99, "e8, m1", nop
    CALLS \f, 3, 99, "e16, m1", nop
    CALLS \f, 3, 99, "e32, m2", nop
    CALLS \f, 3, 99, "e8, mf2", nop
    CALLS \f, 3, 3, "e32, m1", nop
    CALLS \f, 3, 99, "e32, m1", csrwi vstart, 2
    CALLS \f, 3, 99, "e64, m1", nop           /* vill: refused */
    CALLS \f, 3, 99, "e32, m1", csrc mstatus, s8
    CALLS \f, 3, 99, "e32, m1", INITIAL
    CALLS \f, 24, 99, "e16, m2", nop
    CALLS \f, 3, 99, "e16, m2", csrwi vstart, 5
    CALLS \f, 3, 99, "e32, m1", nop
    CALLS \f, 24, 99, "e64, m2", nop          /* and of ELEN 64's own */
    CALLS \f, 3, 3, "e64, m2", nop
    CALLS \f, 3, 99, "e64, m2", INITIAL
    CALLS \f, 3, 99, "e64, m2", csrc mstatus, s8
    CALLS \f, 3, 99, "e64, m2", csrwi vstart, 1
    CALLS \f, 3, 99, "e64, m1", INITIAL
    CALLS \f, 3, 99, "e64, m4", nop
.endm

    li   s8, (3 << 9)           /* mstatus.VS, for the calls with it Off */
    li   s9, (1 << 9)
    ROUTINE f_int
    ROUTINE f_logic
    ROUTINE f_odd
    ROUTINE f_mem
    ROUTINE f_mask
    ROUTINE f_red
    ROUTINE f_wide
    ROUTINE f_declined

    li   a1, 1
done:
    la   t0, tohost
    li   t1, 1
1:  sw   t1, 0(t0)
    j    1b

/* ---------------- the routines: none says what vtype is ------------- */
    .balign 4
f_int:
    addi s5, s5, 1
    vadd.vv  v8, v8, v16
    addi s5, s5, 1
    vsll.vi  v16, v16, 1
    vmul.vv  v24, v8, v16
    vmax.vx  v8, v8, a3
    addi s5, s5, 1
    ret

/* What is the same by words as by elements, if they are looked at so. */
    .balign 4
f_logic:
    vand.vv  v8, v8, v16
    addi s5, s5, 1
    vxor.vi  v16, v16, -1
    vor.vi   v24, v16, 0
    vor.vv   v8, v8, v24
    vand.vi  v16, v16, 6
    addi s5, s5, 1
    vmv.v.i  v24, -1
    vmv.v.v  v24, v8
    vxor.vx  v16, v16, a3
    ret

/* And each with one register that begins no group of two: refused there. */
    .balign 4
f_odd:
    addi s5, s5, 1
    vand.vv  v9, v8, v16
    vor.vv   v8, v9, v16
    vxor.vv  v8, v8, v17
    addi s5, s5, 1
    vand.vi  v11, v16, -1
    vor.vi   v10, v17, 0
    vmv.v.v  v13, v8
    vmv.v.v  v12, v9
    vmv.v.i  v15, 0
    addi s5, s5, 1
    ret

/* EEW 16 whatever SEW is, so the group's size is vtype's to say. */
    .balign 4
f_mem:
    addi s5, s5, 1
    la   t2, ram
    vse8.v   v8, (t2)
    vle16.v  v16, (t2)
    addi s5, s5, 1
    vse32.v  v16, (t2), v0.t
    vle8.v   v24, (t2), v0.t
    ret

    .balign 4
f_mask:
    addi s5, s5, 1
    vmseq.vx v4, v8, a3
    vadd.vi  v8, v8, 5, v0.t
    addi s5, s5, 1
    vmerge.vvm v16, v16, v8, v0
    ret

    .balign 4
f_red:
    addi s5, s5, 1
    vredsum.vs v24, v8, v16
    addi s5, s5, 1
    vmv.x.s t2, v24
    add  s5, s5, t2
    vmv.s.x v8, s5
    ret

/* Reserved at SEW 32, where ELEN stops it: each traps, or widens. */
    .balign 4
f_wide:
    addi s5, s5, 1
    vwaddu.vv v24, v8, v16
    addi s5, s5, 1
    vnsrl.wi v16, v24, 3
    ret

/* A division, which is left to the helper, and then one that is not: what
 * was assumed for the first is not known at the second. */
    .balign 4
f_declined:
    addi s5, s5, 1
    vdivu.vv v24, v8, v16
    vadd.vv  v8, v8, v24
    addi s5, s5, 1
    vremu.vx v16, v8, a3
    vsub.vv  v24, v16, v8
    ret

/* ---- mstatus.VS, every register, vl and vstart into s4; VS on again -- */
    .balign 4
fold:
    csrr t4, mstatus
    and  t4, t4, s8
    MIX  s4, t4
    csrs mstatus, s8
    csrr t4, vl
    MIX  s4, t4
    csrr t4, vstart
    MIX  s4, t4
    csrwi vstart, 0
    la   t0, out
    vs8r.v v0, (t0)
    addi t0, t0, 128
    vs8r.v v8, (t0)
    addi t0, t0, 128
    vs8r.v v16, (t0)
    addi t0, t0, 128
    vs8r.v v24, (t0)
    la   t5, out
    li   t6, 128
1:  lw   t4, 0(t5)
    MIX  s4, t4
    addi t5, t5, 4
    addi t6, t6, -1
    bnez t6, 1b
    ret

/* The cause, the word and where in the routine; then past it. */
    .balign 4
mtrap:
    addi s1, s1, 1
    csrr t4, mcause
    MIX  s3, t4
    csrr t5, mepc
    lw   t4, 0(t5)
    MIX  s3, t4
    sub  t4, t5, s6
    MIX  s3, t4
    addi t5, t5, 4
    csrw mepc, t5
    mret

    .balign 16
pattern:
    .set i, 0
    .rept 128
    .byte (i * 73 + 41) & 0xFF
    .set i, i + 1
    .endr

    .section .tohost, "aw", @progbits
    .balign 64
    .globl tohost
tohost:
    .dword 0
    .globl fromhost
fromhost:
    .dword 0

    .data
    .balign 16
ram: .space 256
out: .space 512
