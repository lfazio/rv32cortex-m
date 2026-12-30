/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vec-config.S - every vtype by each of the three instructions that set
 * one, the register each result goes to, and the length of a mask in
 * memory, against Spike.
 *
 * probe-march: rv32imac_zicsr_zve32x
 * probe-models: spike
 * probe-spike-isa: rv32imac_zicsr_zve32x_zvl128b
 * probe-max-insn: 2000000
 * probe-regs: s1 s2 s3 s4 s5 s6 a1
 *
 *   s1  vsetvl of 0 to 1023 and of those with bits 31, 30 or 11 set, from
 *       four registers, with vl 0, 1, 7, 1000 and -1 asked for: rd, vl,
 *       vtype, and VS, Initial before three of the four. LMUL's reserved encoding is among them, and every SEW
 *       there is not
 *   s2  vsetvli of all its 2,048 immediates and vsetivli of its 1,024
 *   s3  rd x1 and rs1 x0, which is VLMAX; both x0, which keeps vl where
 *       VLMAX stays as it is, vl under it, and is vill where it does not,
 *       or was vill before; vstart is 0 after each
 *   s4  vmv.x.s, vcpop.m, vfirst.m and vsetvli into x1, and into x0
 *   s5  vlm.v and vsm.v for 14 lengths from 0 to 128 bits: the bytes read
 *       and those written, and from a vstart
 *   s6  how many traps, and of what: none is expected but vmv.x.s's under
 *       vill
 *   a1  set once all of it is done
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
    li   s2, 0
    li   s3, 0
    li   s4, 0
    li   s5, 0
    li   s6, 0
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

/* x, mstatus.VS, vl, vtype and vstart into acc; VS Initial again after. */
.macro CFG acc, x
    MIX  \acc, \x
    csrr t4, mstatus
    srli t4, t4, 9
    andi t4, t4, 3
    MIX  \acc, t4
    li   t4, (2 << 9)
    csrc mstatus, t4
    csrr t4, vl
    MIX  \acc, t4
    csrr t4, vtype
    MIX  \acc, t4
    csrr t4, vstart
    MIX  \acc, t4
.endm

/* --- s1: vsetvl ------------------------------------------------------ */
    li   s7, 0                  /* which: vtype, and above it the bits */
    la   s8, avls
1:  andi t0, s7, 1023
    srli t1, s7, 10
    slli t1, t1, 2
    la   t2, highs
    add  t2, t2, t1
    lw   t2, 0(t2)
    or   a2, t0, t2             /* the vtype, in four registers in turn */
    mv   a5, a2
    mv   s11, a2
    mv   t6, a2
    li   t2, 5
    remu t2, s7, t2
    slli t2, t2, 2
    add  t2, s8, t2
    lw   a0, 0(t2)              /* the length */
    csrwi vstart, 3
    vsetvl t0, a0, a2
    CFG  s1, t0
    vsetvl a3, a0, a5
    CFG  s1, a3
    li   a6, 1000
    vsetvl t5, a6, s11
    CFG  s1, t5
    vsetvl s10, zero, t6
    CFG  s1, s10
    addi s7, s7, 1
    li   t0, 4096
    bne  s7, t0, 1b

/* --- s2: vsetvli and vsetivli, each immediate ------------------------ */
    li   a0, 1000
    .set vt, 0
    .rept 2048
    .insn i 0x57, 7, t0, a0, vt - ((vt >> 11) << 12)
    jal  ra, cfg2
    .set vt, vt + 1
    .endr
    .set vt, 0
    .rept 1024
    .word 0xC0000057 | (vt << 20) | (((vt * 7 + (vt >> 5)) & 31) << 15) | (7 << 12) | (5 << 7)
    jal  ra, cfg2
    .set vt, vt + 1
    .endr

/* --- s3: x1 and x0 ---------------------------------------------------- */
.macro BOTH vt:vararg
    csrwi vstart, 2
    vsetvli x1, zero, \vt
    CFG  s3, x1
    li   a0, 3                  /* under VLMAX, where there is as much */
    vsetvli zero, a0, \vt
    CFG  s3, zero
.endm
    BOTH e8, m1, ta, ma
    csrwi vstart, 1
    vsetvli zero, zero, e16, m2, tu, mu     /* vl is still 3 */
    CFG  s3, zero
    vsetvli zero, zero, e32, m4, ta, mu
    CFG  s3, zero
    vsetvli zero, zero, e8, m1, tu, ma
    CFG  s3, zero
    BOTH e16, mf2, ta, ma
    vsetvli zero, zero, e8, mf4, ta, ma
    CFG  s3, zero
    vsetvli zero, zero, e32, m1, ta, ma
    CFG  s3, zero
    vsetvli zero, zero, e32, m2, ta, ma     /* VLMAX moves: vill */
    CFG  s3, zero
    vsetvli zero, zero, e32, m2, ta, ma     /* and is not what it was */
    CFG  s3, zero
    vsetvli zero, zero, e8, m1, ta, ma
    CFG  s3, zero
    BOTH e8, m8, ta, ma
    BOTH e32, m8, ta, ma
    BOTH e8, mf8, ta, ma
    BOTH e64, m1, ta, ma
    BOTH e64, mf2, ta, ma
    vsetvli zero, a0, e32, m1, ta, ma
    li   a2, 0x04
    vsetvl zero, zero, a2                   /* the reserved LMUL */
    CFG  s3, zero

/* --- s4: scalar results into x1 and x0 -------------------------------- */
    vsetivli zero, 16, e8, m1, ta, ma
    vid.v v4
    vmsgtu.vi v5, v4, 5                     /* ten bits, from bit 6 */
    vadd.vi v4, v4, -9
    vmv.x.s x1, v4
    MIX  s4, x1
    vcpop.m x1, v5
    MIX  s4, x1
    vfirst.m x1, v5
    MIX  s4, x1
    vsetvli x1, zero, e16, m2, ta, ma
    MIX  s4, x1
    vmv.x.s x0, v4
    MIX  s4, x0
    vcpop.m x0, v5
    MIX  s4, x0
    vfirst.m x0, v5
    MIX  s4, x0
    li   a0, 5
    vsetvli x0, a0, e8, m1, ta, ma
    MIX  s4, x0
    csrr t0, vl
    MIX  s4, t0

/* --- s5: a mask in memory ---------------------------------------------- */
    la   s7, lengths
    li   s8, 28                  /* the lengths, then again from byte 2 */
2:  lw   a0, 0(s7)
    li   t1, 128
    vsetvli zero, t1, e8, m8, ta, ma
    vmv.v.i v8, 9
    la   a2, pattern
    li   t1, 14
    vsetvli zero, a0, e8, m8, ta, ma
    bgtu s8, t1, 3f
    csrwi vstart, 2
3:  vlm.v v9, (a2)
    csrr t4, vstart
    MIX  s5, t4
    la   a3, buf
    vsetivli zero, 16, e32, m8, ta, ma
    vse32.v v8, (a3)
    jal  ra, buf5
    la   a2, pattern + 32
    vl1re8.v v7, (a2)
    vsetvli zero, a0, e8, m8, ta, ma
    li   t1, 14
    bgtu s8, t1, 3f
    csrwi vstart, 2
3:  vsm.v v7, (a3)
    jal  ra, buf5
    addi s7, s7, 4
    addi s8, s8, -1
    li   t1, 14
    bne  s8, t1, 4f
    la   s7, lengths
4:  bnez s8, 2b

/* --- s6: and what is refused ------------------------------------------- */
    vsetvli zero, zero, e8, m1, ta, ma
    vsetvli zero, a0, e64, mf8, ta, ma
    vmv.x.s t0, v5

    li   a1, 1
    la   t0, tohost
    li   t1, 1
1:  sw   t1, 0(t0)
    j    1b

cfg2:
    CFG  s2, t0
    ret

/* The 64 bytes at buf into s5. */
buf5:
    la   t5, buf
    li   t6, 16
1:  lw   t4, 0(t5)
    MIX  s5, t4
    addi t5, t5, 4
    addi t6, t6, -1
    bnez t6, 1b
    ret

    .balign 4
mtrap:
    csrr t4, mcause
    MIX  s6, t4
    csrr t5, mepc
    lw   t4, 0(t5)
    MIX  s6, t4
    addi t5, t5, 4
    csrw mepc, t5
    mret

    .data
    .align 6
    .globl tohost
tohost: .quad 0
    .globl fromhost
fromhost: .quad 0
    .align 4
avls:
    .word 0, 1, 7, 1000, -1
highs:
    .word 0, 0x80000000, 0x40000000, 0x800
lengths:
    .word 0, 1, 7, 8, 9, 16, 17, 63, 64, 65, 72, 120, 121, 128
    .align 6
pattern:
    .set n, 1
    .rept 64
    .byte (n * 0x6D + (n >> 3)) & 0xFF
    .set n, n + 1
    .endr
    .align 6
buf:
    .space 512
