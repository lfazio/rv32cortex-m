/* SPDX-License-Identifier: Apache-2.0 */
/*
 * misaligned.S - which address a misaligned access reports when a part of it
 * is refused.
 *
 * probe-march: rv32imafd_zicsr
 * probe-models: sail spike
 * probe-spike-isa: rv32imafdc_zicsr_zicclsm
 * probe-misaligned: yes
 * probe-regs: s0 s2 s3 s4 s5 s6 s7 s8 s9 a0 a1 a2 a3 a4 a5
 * probe-permitted: spike s0 s2 s3 s4 s5 s6 -- each page is a portion
 * probe-permitted: sail s8 -- each aligned piece is one, for a PMP entry
 *
 *   scripts/run-probe.py tests/arch-test/probes/misaligned.S
 *
 * "mtval will contain the virtual address of the portion of the access that
 * caused the fault." The RAM ends at 0x80800000, and what runs past it is
 * refused in its second portion -- if it has two, which is the hart's to say
 * and which the models say differently. Spike cuts an access where a page
 * ends, reports the second page and has stored in the first. Sail reports the
 * whole access where no memory is, and the aligned piece where a PMP entry
 * ends. Here an access is one, but across two pages of an address space
 * (split_access), and none of it is made if a part is refused.
 *
 *   s0  lw   at the end - 2, in M: mtval
 *   s2  sw   at the end - 2, in M: mtval
 *   s3  the halfword below the end after it: a store that is refused has not
 *       been made in part
 *   s4  lhu  at the end - 1
 *   s5  fld  at the end - 3
 *   s6  fsd  at the end - 5
 *   s7  the causes of the five, a digit each, the first the highest
 *   s8  lw   in U, half in a PMP entry that lets it and half in none: mtval,
 *       less the RAM's base
 *   s9  its cause, and the cause of the same half in the entry before
 *   a2  lw   over two pages, by Sv32, the first of no memory and the second
 *       not mapped: mcause, and a3 mtval -- the lowest part refused, whatever
 *       refused it
 *   a4  the same the other way round, the first page of the RAM and the
 *       second of no memory: mcause, and a5 mtval
 *   a0  sw   over the first two: mcause
 *   a1  set once all of it is done
 */
    .option norvc
    .section .text.init
    .globl rvtest_entry_point
rvtest_entry_point:
    la   t0, mtrap
    csrw mtvec, t0
    li   t0, 0x2000
    csrs mstatus, t0
    li   s7, 0
    li   a1, 0
    li   t1, 0x80800000

    li   t2, 0x5aa5
    sh   t2, -2(t1)

    li   a6, 0
    lw   a0, -2(t1)
    mv   s0, a6
    li   a6, 0
    sw   zero, -2(t1)
    mv   s2, a6
    lhu  s3, -2(t1)
    li   a6, 0
    lhu  a0, -1(t1)
    mv   s4, a6
    li   a6, 0
    fld  fa0, -3(t1)
    mv   s5, a6
    li   a6, 0
    fsd  fa0, -5(t1)
    mv   s6, a6

/* U: entry 0 the code, entry 1 [half, half + 64) by TOR, nothing past it */
    la   t0, half
    srli t0, t0, 2
    csrw pmpaddr1, t0
    addi t0, t0, 16
    csrw pmpaddr2, t0
    li   t0, 0x80000000         /* NAPOT, 4 KiB: the text */
    srli t0, t0, 2
    ori  t0, t0, 0x1ff
    csrw pmpaddr0, t0
    li   t0, 0x0b001d           /* NAPOT RX; off; TOR RW */
    csrw pmpcfg0, t0
    la   t0, user
    csrw mepc, t0
    li   t0, (3 << 11)
    csrc mstatus, t0
    mv   s11, s7
    li   s7, 0
    la   t1, half
    mret

    .align 2
user:
    li   a6, 0
    lw   a0, 62(t1)
    mv   s8, a6
    lw   a0, -2(t1)
    ecall

    .align 2
mtrap:
    csrr a6, mtval
    csrr t5, mcause
    li   t6, 8
    beq  t5, t6, done
    slli s7, s7, 4
    or   s7, s7, t5
    csrr t5, mepc
    addi t5, t5, 4
    csrw mepc, t5
    mret

done:
    mv   s9, s7
    mv   s7, s11
    la   t1, half
    sub  s8, s8, t1

/* Sv32, from M by MPRV: 0x00400000 is a page of no memory, the one after it
 * not mapped, 0x00402000 the RAM's and 0x00403000 the first's again */
    la   t0, mtrap2
    csrw mtvec, t0
    csrw pmpcfg0, zero
    li   t0, -1
    csrw pmpaddr0, t0
    li   t0, 0x1f
    csrw pmpcfg0, t0
    la   t0, root
    la   t1, leaves
    srli t2, t1, 2
    ori  t2, t2, 1
    sw   t2, 4(t0)
    li   t2, (0xC0000000 >> 2) | 0xC7       /* D A W R V */
    sw   t2, 0(t1)
    sw   zero, 4(t1)
    sw   t2, 12(t1)
    srli t2, t0, 2
    ori  t2, t2, 0xC7
    sw   t2, 8(t1)
    srli t2, t0, 12
    li   t3, 0x80000000
    or   t2, t2, t3
    csrw satp, t2
    sfence.vma
    li   t0, 3 << 11
    csrc mstatus, t0
    li   t0, (1 << 11) | (1 << 17)          /* S by MPRV */
    csrs mstatus, t0
    li   t1, 0x00400FFE
    li   t2, 0x00402FFE
    lw   t3, 0(t1)
    mv   a2, a7
    mv   a3, a6
    lw   t3, 0(t2)
    mv   a4, a7
    mv   a5, a6
    sw   t3, 0(t1)
    mv   a0, a7
    li   t0, 1 << 17
    csrc mstatus, t0
    csrw satp, zero
    sfence.vma
    j    finish

    .align 2
mtrap2:
    csrr a6, mtval
    csrr a7, mcause
    csrr t5, mepc
    addi t5, t5, 4
    csrw mepc, t5
    li   t5, 3 << 11
    csrc mstatus, t5
    li   t5, (1 << 11) | (1 << 17)
    csrs mstatus, t5
    /* back in M, and MPP S: MRET would leave it */
    csrr t5, mepc
    jr   t5

finish:
    li   a1, 1
    la   t0, tohost
    li   t1, 1
    sw   t1, 0(t0)
1:  j    1b

    .data
    .align 6
    .globl tohost
tohost: .quad 0
    .globl fromhost
fromhost: .quad 0
    .align 6
    .zero 64
half:
    .zero 128
    .balign 4096
root:
    .zero 4096
leaves:
    .zero 4096
