/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vec-e64-fault.S - elements of 64 bits that fault, against Spike: on an
 * RV32 an element is two of its words, so one can be refused by its first
 * half, by its second, or by a hole that lies in the middle -- and what is
 * reported, what was written before it and where the access resumes are the
 * questions vec-fault.S asks of a word.
 *
 * probe-march: rv32imac_zicsr_zve64x
 * probe-models: spike
 * probe-spike-isa: rv32imac_zicsr_zicclsm_zve64x_zvl128b
 * probe-regs: s1 s2 s3 s4 s5 s6 s7 s8 s9 s10 a1 a2
 *
 * A locked PMP entry with no permissions makes fbuf + 16 to + 31 a hole
 * even to M-mode, and the RAM both have ends at 0x80800000. Every access
 * but the restarted ones is made at each of four offsets from where its
 * elements would be aligned, 0, 4, 1 and 7 bytes: a word's boundary in the
 * element's middle, and bytes on each side of it.
 *
 *   s1  vle64.v over the hole's start; s2  vse64.v the same
 *   s3  vle64.v from inside the hole to its end; s4  vle64ff.v over its start
 *   s5  vlse64.v and vsse64.v backwards into its end
 *   s6  vluxei16.v and vsuxei8.v, element 1 in it
 *   s7  vlseg2e64.v, vsseg2e64.v: the second field in it
 *   s8  vle64.v and vse64.v over the end of RAM, and vl2re64.v: with no
 *       element across it. Of one that is, Spike writes the bytes there are
 *       and reports the first there is not; this core and Sail refuse it
 *       whole and report its start (a word's `sw` the same), and the
 *       privileged specification lets a hart split an access as it likes
 *   s9  masked: the hole's three elements off, so that no trap comes and
 *       the two behind it are loaded; and the first of them alone off
 *   s10 vle64.v and vlseg2e64.v restarted from the vstart they left
 *   a2  every trap: cause, mtval less fbuf or less the RAM's end, vstart
 *   a1  how many traps there were
 */
    .option norvc
    .section .text.init
    .globl rvtest_entry_point
rvtest_entry_point:
    la   t0, mtrap
    csrw mtvec, t0
    li   t0, (1 << 9)           /* mstatus.VS Initial: Spike resets it Off */
    csrs mstatus, t0
    li   s0, 0                  /* 1: restart from alt */
    li   s1, 0
    li   s2, 0
    li   s3, 0
    li   s4, 0
    li   s5, 0
    li   s6, 0
    li   s7, 0
    li   s8, 0
    li   s9, 0
    li   s10, 0
    li   a1, 0
    li   a2, 0
    li   a4, 0x80800000         /* the first byte past RAM */

    /* The hole: 16 bytes at fbuf + 16, NAPOT, locked, no permissions. */
    la   t0, fbuf + 16
    srli t0, t0, 2
    ori  t0, t0, 1
    csrw pmpaddr0, t0
    li   t0, 0x98
    csrw pmpcfg0, t0

/* acc = (rotl(acc, 5) ^ x) * an odd constant: see vec-fault.S. */
.macro MIX acc, x
    slli t3, \acc, 5
    srli \acc, \acc, 27
    or   \acc, \acc, t3
    xor  \acc, \acc, \x
    li   t3, 0x9E3779B1
    mul  \acc, \acc, t3
.endm

/* Fold the n words at t5 into acc. */
.macro FOLD acc, n
    li   t6, \n
1:  lw   t4, 0(t5)
    MIX  \acc, t4
    addi t5, t5, 4
    addi t6, t6, -1
    bnez t6, 1b
.endm

/* Fold four registers at v, vl and vstart into acc. */
.macro FOLDV4 acc, v
    la   t5, vbuf
    vs4r.v \v, (t5)
    FOLD \acc, 16
    csrr t1, vl
    MIX  \acc, t1
    csrr t1, vstart
    MIX  \acc, t1
.endm

/* Fold fbuf, but for the hole, and put it back. */
.macro FOLDBUF acc
    la   t5, fbuf
    FOLD \acc, 4
    la   t5, fbuf + 32
    FOLD \acc, 8
    la   t0, fbuf
    li   t1, 0x10000001
    sw   t1, 0(t0)
    sw   t1, 4(t0)
    sw   t1, 8(t0)
    sw   t1, 12(t0)
    sw   t1, 32(t0)
    sw   t1, 36(t0)
.endm

/* v4 to v7, a pattern; vtype e64, m2, vl 4. */
.macro CLEAR
    vsetivli zero, 16, e32, m4, ta, ma
    li   t0, 0x0BADF00D
    vmv.v.x v4, t0
    vsetivli zero, 4, e64, m2, ta, mu
.endm

    la   a6, offsets
    li   a7, 4
again:
    lw   a5, 0(a6)              /* this turn's offset */

/* --- s1, s2: over the hole's start ---------------------------------- */
    CLEAR
    la   a0, fbuf
    add  a0, a0, a5
    vle64.v v4, (a0)
    FOLDV4 s1, v4
    CLEAR
    la   a0, fbuf
    add  a0, a0, a5
    vse64.v v4, (a0)
    FOLDBUF s2

/* --- s3: from inside it to its end ---------------------------------- */
    CLEAR
    la   a0, fbuf + 24
    add  a0, a0, a5
    vle64.v v4, (a0)
    FOLDV4 s3, v4

/* --- s4: fault-only-first ------------------------------------------- */
    CLEAR
    la   a0, fbuf
    add  a0, a0, a5
    vle64ff.v v4, (a0)
    FOLDV4 s4, v4

/* --- s5: strided, backwards ----------------------------------------- */
    CLEAR
    la   a0, fbuf + 40
    add  a0, a0, a5
    li   t0, -8
    vlse64.v v4, (a0), t0
    FOLDV4 s5, v4
    CLEAR
    la   a0, fbuf + 40
    add  a0, a0, a5
    li   t0, -8
    vsse64.v v4, (a0), t0
    FOLDBUF s5

/* --- s6: indexed ---------------------------------------------------- */
    CLEAR
    vsetvli zero, zero, e16, mf2, ta, ma
    la   t0, idx16
    vle16.v v12, (t0)
    vsetvli zero, zero, e8, mf4, ta, ma
    la   t0, idx8
    vle8.v v13, (t0)
    vsetvli zero, zero, e64, m2, ta, ma
    la   a0, fbuf
    add  a0, a0, a5
    vluxei16.v v4, (a0), v12
    FOLDV4 s6, v4
    CLEAR
    la   a0, fbuf
    add  a0, a0, a5
    vsuxei8.v v4, (a0), v13
    FOLDBUF s6

/* --- s7: segments --------------------------------------------------- */
    CLEAR
    la   a0, fbuf + 8
    add  a0, a0, a5
    vlseg2e64.v v4, (a0)
    FOLDV4 s7, v4
    CLEAR
    la   a0, fbuf + 8
    add  a0, a0, a5
    vsseg2e64.v v4, (a0)
    FOLDBUF s7

/* --- s8: over the end of RAM, 0 or 8 bytes along ---------------------- */
    CLEAR
    andi a5, a5, 1
    slli a5, a5, 3
    addi a0, a4, -16
    add  a0, a0, a5
    vse64.v v4, (a0)
    lw   t1, -16(a4)
    MIX  s8, t1
    lw   t1, -12(a4)
    MIX  s8, t1
    lw   t1, -8(a4)
    MIX  s8, t1
    lw   t1, -4(a4)
    MIX  s8, t1
    vsetivli zero, 4, e64, m2, ta, ma
    vadd.vi v4, v4, 5
    addi a0, a4, -16
    add  a0, a0, a5
    vle64.v v4, (a0)
    FOLDV4 s8, v4
    CLEAR
    addi a0, a4, -24
    add  a0, a0, a5
    vl2re64.v v4, (a0)
    FOLDV4 s8, v4
    lw   a5, 0(a6)

/* --- s9: masked, elements 1 to 3 off, then 2 alone ------------------- */
    li   t0, 0xF1
    vsetivli zero, 1, e8, m1, ta, ma
    vmv.s.x v0, t0
    CLEAR
    vsetivli zero, 6, e64, m4, ta, mu
    la   a0, fbuf
    add  a0, a0, a5
    vle64.v v4, (a0), v0.t
    FOLDV4 s9, v4
    li   t0, 0xFB
    vsetivli zero, 1, e8, m1, ta, ma
    vmv.s.x v0, t0
    CLEAR
    la   a0, fbuf
    add  a0, a0, a5
    vle64.v v4, (a0), v0.t
    FOLDV4 s9, v4

/* --- s10: restarted from alt ---------------------------------------- */
    CLEAR
    la   a0, fbuf
    add  a0, a0, a5
    li   s0, 1
    vle64.v v4, (a0)
    li   s0, 0
    FOLDV4 s10, v4
    CLEAR
    la   a0, fbuf
    add  a0, a0, a5
    li   s0, 1
    vlseg2e64.v v4, (a0)
    li   s0, 0
    FOLDV4 s10, v4

    addi a6, a6, 4
    addi a7, a7, -1
    beqz a7, 5f
    j    again
5:
    la   t0, tohost
    li   t1, 1
    sw   t1, 0(t0)
2:  j    2b

/* Any trap: mcause, mtval less fbuf (or the RAM's end), vstart into a2.
 * Restart with a0 at alt if s0 is set; else past it, vstart cleared. */
    .align 2
mtrap:
    addi a1, a1, 1
    csrr t1, mcause
    MIX  a2, t1
    csrr t1, mtval
    la   t2, fbuf
    bltu t1, a4, 4f
    mv   t2, a4
4:  sub  t1, t1, t2
    MIX  a2, t1
    csrr t1, vstart
    MIX  a2, t1
    beqz s0, 3f
    la   a0, alt
    mret
3:  csrw vstart, zero
    csrr t1, mepc
    addi t1, t1, 4
    csrw mepc, t1
    mret

    .data
    .align 6
    .globl tohost
tohost: .quad 0
    .globl fromhost
fromhost: .quad 0
    .align 6
fbuf:
    .word 0x10000001, 0x10000001, 0x10000001, 0x10000001
    .word 0xDEAD0005, 0xDEAD0006, 0xDEAD0007, 0xDEAD0008  /* the hole */
    .word 0x10000001, 0x10000001, 0x1000000B, 0x1000000C
    .word 0x1000000D, 0x1000000E, 0x1000000F, 0x10000010
    .word 0x10000011, 0x10000012, 0x10000013, 0x10000014
    .word 0x10000015, 0x10000016, 0x10000017, 0x10000018
    .align 6
alt:
    .word 0x20000001, 0x20000002, 0x20000003, 0x20000004
    .word 0x20000005, 0x20000006, 0x20000007, 0x20000008
    .word 0x20000009, 0x2000000A, 0x2000000B, 0x2000000C
    .word 0x2000000D, 0x2000000E, 0x2000000F, 0x20000010
offsets:
    .word 0, 4, 1, 7
idx16:
    .half 0, 20, 40, 48
idx8:
    .byte 40, 12, 0, 48
    .align 6
vbuf:
    .space 512
