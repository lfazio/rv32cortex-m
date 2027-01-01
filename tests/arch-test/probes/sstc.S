/* SPDX-License-Identifier: Apache-2.0 */
/*
 * sstc.S - what Sail and Spike do with stimecmp and menvcfg's STCE.
 *
 * probe-march: rv32ima_zicsr
 * probe-models: sail spike
 * probe-spike-isa: rv32ima_zicsr_zicntr_sstc
 * probe-regs: s1 s2 s3 s4 s5 s6 s7 s8 s9 s10 s11 a2 a3 a4 a5
 *
 * riscv-arch-test has coverpoints for Sstc and no suite. Time is each
 * simulator's own, so nothing here depends on it: a compare of 0 is always
 * due and one of all ones never. tests/guest/isatest.c has a compare that
 * time reaches.
 *
 *   s1   15 once every case was reached
 *   s2   menvcfgh after writing all ones, its bit 31
 *   s3   stimecmp and stimecmph written and read back in M, STCE clear
 *   s4   mip's STIP after M wrote it with STCE clear: 1, and 0
 *   s5   STIP with STCE set and a compare of 0, and after M cleared it
 *   s6   STIP with a compare of all ones, and after M set it
 *   s7   STIP by the high half alone: 0, then 1
 *   s8   the causes of S reading stimecmp: STCE clear, TM clear, both set
 *   s9   the same of writing stimecmph
 *   s10  scause in S's handler, a compare of 0 with the interrupt delegated
 *   s11  sip in that handler, and after it has moved the compare
 *   a2   mcause where it is not delegated
 *   a3   the cause of U reading stimecmp with everything allowed
 *   a4   STIP once STCE is clear again, written by M: 1, and 0
 *   a5   how many traps there were
 */
    .equ stimecmp, 0x14D
    .equ stimecmph, 0x15D
    .equ menvcfgh, 0x31A
    .equ STIP, 1 << 5

    .option norvc
    .section .text.init
    .globl rvtest_entry_point
rvtest_entry_point:
    la   t0, mtrap
    csrw mtvec, t0
    la   t0, strap
    csrw stvec, t0
    li   t0, -1
    csrw pmpaddr0, t0
    li   t0, 0x1F
    csrw pmpcfg0, t0
    li   t0, STIP
    csrw mideleg, t0
    li   s1, 0
    li   s8, 0
    li   s9, 0
    li   s10, 0
    li   s11, 0
    li   a2, 0
    li   a3, 0
    li   a5, 0
    li   t6, 0                   /* what the last trap's cause was */
    li   t5, 0                   /* 1: the interrupt is M's to answer */

/* STIP into the low bit of acc, over what it had */
.macro STIP_TO acc
    csrr t0, mip
    srli t0, t0, 5
    andi t0, t0, 1
    slli \acc, \acc, 1
    or   \acc, \acc, t0
.endm

/* ---- the registers, in M with STCE clear ---- */
    csrw menvcfgh, zero
    li   t0, 0x12345678
    csrw stimecmp, t0
    li   t1, 0x9ABCDEF1
    csrw stimecmph, t1
    csrr t2, stimecmp
    csrr t3, stimecmph
    slli t3, t3, 4
    xor  s3, t2, t3
    li   s4, 0
    li   t1, STIP
    csrs mip, t1
    STIP_TO s4
    csrc mip, t1
    STIP_TO s4
    li   t0, -1
    csrw stimecmp, t0
    csrw stimecmph, t0
    li   t0, -1
    csrw menvcfgh, t0
    csrr s2, menvcfgh
    srli s2, s2, 31
    addi s1, s1, 1

/* ---- STIP is the compare's ---- */
    li   s5, 0
    csrw stimecmph, zero
    csrw stimecmp, zero
    STIP_TO s5
    csrc mip, t1
    STIP_TO s5
    csrw mip, zero
    STIP_TO s5
    li   s6, 0
    li   t0, -1
    csrw stimecmph, t0
    csrw stimecmp, t0
    STIP_TO s6
    csrs mip, t1
    STIP_TO s6
    li   s7, 0
    csrw stimecmp, zero          /* FFFFFFFF_00000000 */
    STIP_TO s7
    csrw stimecmph, zero         /* 0 */
    STIP_TO s7
    addi s1, s1, 2

/* ---- who may reach it ---- */
.macro AS_S_WITH envh, ten
    li   t0, \envh
    csrw menvcfgh, t0
    li   t0, \ten
    csrw mcounteren, t0
    li   t0, 3 << 11
    csrc mstatus, t0
    li   t0, 1 << 11
    csrs mstatus, t0
    la   t0, 77f
    csrw mepc, t0
    mret
77:
.endm
.macro BACK_TO_M
    ecall                        /* mtrap returns to M behind it */
.endm
.macro ASK envh, ten
    AS_S_WITH \envh, \ten
    li   t6, 0
    csrr t0, stimecmp
    slli s8, s8, 8
    or   s8, s8, t6
    li   t6, 0
    li   t0, -1
    csrw stimecmph, t0
    slli s9, s9, 8
    or   s9, s9, t6
    BACK_TO_M
.endm
    li   t0, -1
    csrw stimecmph, t0
    ASK 0, 2
    ASK 0x80000000, 5
    ASK 0x80000000, 2
    addi s1, s1, 4

/* ---- the interrupt ---- */
    li   t0, STIP
    csrw mie, t0
    AS_S_WITH 0x80000000, 2
    csrsi sstatus, 2             /* SIE */
    csrw stimecmp, zero
    csrw stimecmph, zero
    .rept 8
    nop
    .endr
    BACK_TO_M
    csrw mideleg, zero
    li   t5, 1
    csrw stimecmph, zero         /* due, and M's */
    csrsi mstatus, 8             /* MIE */
    .rept 8
    nop
    .endr
    csrci mstatus, 8
    csrw mie, zero

/* ---- from U ---- */
    li   t0, 2
    csrw scounteren, t0
    li   t0, 3 << 11
    csrc mstatus, t0
    la   t0, 1f
    csrw mepc, t0
    mret
1:  li   t6, 0
    csrr t0, stimecmp
    mv   a3, t6
    BACK_TO_M

/* ---- and STCE clear again ---- */
    csrw menvcfgh, zero
    li   a4, 0
    li   t1, STIP
    csrs mip, t1
    STIP_TO a4
    csrc mip, t1
    STIP_TO a4
    addi s1, s1, 8

    la   t0, tohost
    li   t1, 1
    sw   t1, 0(t0)
    sw   zero, 4(t0)
9:  j    9b

/* M's: an ecall comes back to M, anything refused is stepped over, and the
 * interrupt has its compare moved away. */
    .balign 4
mtrap:
    addi a5, a5, 1
    csrr t6, mcause
    bltz t6, 2f
    csrr t4, mepc
    addi t4, t4, 4
    csrw mepc, t4
    li   t4, 8
    blt  t6, t4, 1f              /* 8 and 9 are an ecall from U and S */
    li   t4, 3 << 11
    csrs mstatus, t4
1:  mret
2:  mv   a2, t6
    li   t4, -1
    csrw stimecmph, t4
    mret

    .balign 4
strap:
    addi a5, a5, 1
    csrr s10, scause
    csrr s11, sip
    li   t4, -1
    csrw stimecmph, t4
    csrr t4, sip
    slli s11, s11, 8
    or   s11, s11, t4
    sret

    .section .tohost, "aw", @progbits
    .balign 64
    .globl tohost
tohost: .dword 0
    .globl fromhost
fromhost: .dword 0
