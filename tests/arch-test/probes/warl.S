/* SPDX-License-Identifier: Apache-2.0 */
/*
 * warl.S - what fuzz-rv32-spike found the interpreter and the JIT to have
 * wrong alike, asked of both models.
 *
 * probe-march: rv32imaf_zicsr_zifencei_zicboz_zicbom
 * probe-models: sail spike
 * probe-spike-isa: rv32imafc_zicsr_zifencei_zicboz_zicbom_zicntr
 * probe-regs: s1 s2 s3 s4 s5 s6 s7 s8 s9 s10 a1
 * probe-permitted: spike s3 -- W without R is reserved, and it leaves X
 * probe-permitted: sail s6 -- it has no triggers, and so no tinfo
 * probe-permitted: spike s7 -- 64 entries of which 48 read as zero, or 16
 *
 *   scripts/run-probe.py tests/arch-test/probes/warl.S
 *
 *   s1  MISC-MEM with each funct3, a bit for each that traps
 *   s2  mstatus.MPP after 2, which is no mode, is written over 3 and over 1
 *   s3  pmpcfg0's four entries written W, WX, W and NA4, RW
 *   s4  minstret over a setting of mcountinhibit.IR, and over a clearing
 *   s5  cbo.zero, cbo.clean of nowhere: mtval, the block's 42nd byte
 *   s6  tinfo written: does it trap
 *   s7  pmpcfg4 and pmpaddr16 read, with 16 entries: do they trap
 *   s8  with mstatus.FS off, fflags read, written, set and frm written: a
 *       bit for each that traps; and FS after each of fflags written with
 *       another value, written with its own, set with 0 bits (no write), and
 *       read, from Clean: two bits each
 *   s9  mtvec and stvec written with mode 3 over mode 1: the low byte of each
 *   s10 all ones written to medeleg, menvcfg and senvcfg: the low half, and
 *       the low byte of each
 *   a1  set once all of it is done
 */
    .option norvc
    .section .text.init
    .globl rvtest_entry_point
rvtest_entry_point:
    la   t0, mtrap
    csrw mtvec, t0
    li   s1, 0
    li   s2, 0
    li   s3, 0
    li   s4, 0
    li   s5, 0
    li   s6, 0
    li   s7, 0
    li   a1, 0

/* 1 in a7 if it trapped */
.macro TRIED
    li   a7, 0
.endm

/* MISC-MEM, rd 0, rs1 a block of our own, funct12 0 */
    la   a0, block
.macro MISCMEM f3
    TRIED
    .word (10 << 15) | (\f3 << 12) | 0x0F
    slli a7, a7, \f3
    or   s1, s1, a7
.endm
    MISCMEM 0
    MISCMEM 1
    MISCMEM 2
    MISCMEM 3
    MISCMEM 4
    MISCMEM 5
    MISCMEM 6
    MISCMEM 7

/* MPP */
    li   t0, (3 << 11)
    li   t1, (2 << 11)
    csrs mstatus, t0
    csrc mstatus, t0
    csrs mstatus, t0            /* 3 */
    csrr t2, mstatus
    not  t3, t0
    and  t2, t2, t3
    or   t2, t2, t1
    csrw mstatus, t2            /* 2 over 3 */
    csrr t4, mstatus
    srli t4, t4, 11
    andi t4, t4, 3
    slli s2, t4, 4
    and  t2, t2, t3
    li   t4, (1 << 11)
    or   t4, t4, t2
    csrw mstatus, t4            /* 1 */
    or   t2, t2, t1
    csrw mstatus, t2            /* 2 over 1 */
    csrr t4, mstatus
    srli t4, t4, 11
    andi t4, t4, 3
    or   s2, s2, t4

/* pmpcfg: W; W and X; W, NA4; R and W */
    csrw pmpaddr0, zero
    csrw pmpaddr1, zero
    csrw pmpaddr2, zero
    csrw pmpaddr3, zero
    li   t0, 0x03120602
    csrw pmpcfg0, t0
    csrr s3, pmpcfg0
    csrw pmpcfg0, zero

/* minstret: what the instruction that sets IR, and the one that clears it,
 * are to a count that is read on both sides */
    csrr t0, minstret
    csrsi mcountinhibit, 4
    nop
    nop
    csrr t1, minstret
    csrci mcountinhibit, 4
    nop
    csrr t2, minstret
    sub  t1, t1, t0
    sub  t2, t2, t0
    slli t1, t1, 8
    or   s4, t1, t2

/* a block that is nowhere, by an address within it */
    li   a0, 0xC000002A
    li   a6, 0
    TRIED
    .word (4 << 20) | (10 << 15) | (2 << 12) | 0x0F     /* cbo.zero */
    slli s5, a6, 16
    li   a6, 0
    .word (1 << 20) | (10 << 15) | (2 << 12) | 0x0F     /* cbo.clean */
    slli a6, a6, 16
    srli a6, a6, 16
    or   s5, s5, a6

    TRIED
    csrw 0x7A4, zero
    mv   s6, a7

    TRIED
    csrr t0, 0x3A4
    slli s7, a7, 4
    TRIED
    csrr t0, 0x3C0
    or   s7, s7, a7

/* the FPU off */
    li   s8, 0
    li   t0, (3 << 13)
    csrc mstatus, t0
    TRIED
    csrr t1, fflags
    or   s8, s8, a7
    TRIED
    csrw fflags, zero
    slli a7, a7, 1
    or   s8, s8, a7
    TRIED
    csrsi fflags, 1
    slli a7, a7, 2
    or   s8, s8, a7
    TRIED
    csrwi frm, 1
    slli a7, a7, 3
    or   s8, s8, a7

.macro FSAFTER insn:vararg
    li   t0, (3 << 13)
    csrc mstatus, t0
    li   t1, (2 << 13)
    csrs mstatus, t1            /* Clean */
    \insn
    csrr t1, mstatus
    srli t1, t1, 13
    andi t1, t1, 3
    slli s8, s8, 2
    or   s8, s8, t1
.endm
    FSAFTER csrwi fflags, 5
    FSAFTER csrwi fflags, 5
    FSAFTER csrsi fflags, 0
    FSAFTER csrr t2, fflags

/* a mode that is reserved */
    csrr t6, mtvec
    li   t0, 0x80000401
    csrw stvec, t0
    li   t1, 0x80000503
    csrw stvec, t1
    csrr s9, stvec
    slli s9, s9, 16
    csrw mtvec, t0
    csrw mtvec, t1
    csrr t2, mtvec
    csrw mtvec, t6
    slli t2, t2, 16
    srli t2, t2, 16
    or   s9, s9, t2

    li   t0, -1
    csrw medeleg, t0
    csrr s10, medeleg
    slli s10, s10, 16
    csrw menvcfg, t0
    csrr t1, menvcfg
    andi t1, t1, 0xff
    slli t1, t1, 8
    or   s10, s10, t1
    csrw senvcfg, t0
    csrr t1, senvcfg
    andi t1, t1, 0xff
    or   s10, s10, t1

    li   a1, 1
    la   t0, tohost
    li   t1, 1
    sw   t1, 0(t0)
1:  j    1b

    .align 2
mtrap:
    li   a7, 1
    csrr a6, mtval
    csrr t5, mepc
    addi t5, t5, 4
    csrw mepc, t5
    li   t5, (3 << 11)
    csrs mstatus, t5
    mret

    .data
    .align 6
    .globl tohost
tohost: .quad 0
    .globl fromhost
fromhost: .quad 0
    .align 6
block:
    .zero 64
