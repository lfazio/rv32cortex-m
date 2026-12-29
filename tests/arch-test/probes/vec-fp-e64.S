/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vec-fp-e64.S - vec-fp2.S for doubles: vfrec7 and vfrsqrt7 at SEW 64
 * against Spike, every entry of both estimate tables, at several exponents,
 * both signs; results that come out subnormal, one and two places down;
 * subnormal inputs, those too small for a finite reciprocal under each
 * rounding mode and sign. And each conversion that has a double or an
 * integer of 64 bits at one end, over the same bits and over each power of
 * two with its neighbours, in all five roundings and to odd.
 *
 * probe-march: rv32imafdc_zicsr_zbb_zve64d
 * probe-models: spike
 * probe-spike-isa: rv32imafdc_zicsr_zbb_zve64d_zvl128b
 * probe-max-insn: 1000000
 * probe-regs: s1 s2 s3 s4 s5 s6 s7 s8 s9 a1
 *
 *   s1  vfrec7, exponents 1023 and 200, both signs: every entry
 *   s2  vfrec7, exponents 2044, 2045 and 2046: normal, then subnormal
 *   s3  vfrec7, subnormal inputs, five roundings, both signs
 *   s4  vfrsqrt7, exponents 1022/1023 and 1600/1601: every entry
 *   s5  vfrsqrt7, subnormal inputs, and negative ones
 *   s6  a double to an integer of 64 and of 32 bits, five roundings
 *   s7  an integer of 64 and of 32 bits to a double, and of 64 to a single
 *   s8  a double to a single, five roundings and to odd; a single to a
 *       double and to an integer of 64 bits
 *   s9  fflags after each instruction
 *   a1  set once every case has run
 */
    .option norvc
    .section .text.init
    .globl rvtest_entry_point
rvtest_entry_point:
    li   t0, (1 << 13) | (1 << 9)  /* FS and VS Initial */
    csrs mstatus, t0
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
    csrw fflags, zero
    csrwi frm, 0
    li   t2, 0x9E3779B1
    la   t5, vbuf
    j    start

/* acc = rotl(acc ^ x, 5) * an odd constant, in t2: vec-fault.S's, shorter,
 * for Spike's log of a run is what a probe's time goes on. */
.macro MIX acc, x
    xor  \acc, \acc, \x
    rori \acc, \acc, 27
    mul  \acc, \acc, t2
.endm

/* Fold v8, 32 words, into acc, and fflags into s9. */
.macro FOLD acc
    vs8r.v v8, (t5)
    .set o, 0
    .rept 32
    lw   t4, o(t5)
    MIX  \acc, t4
    .set o, o + 4
    .endr
    csrrw t4, fflags, zero
    MIX  s9, t4
.endm

/*
 * v16 = 16 doubles whose high words are a0, a0 + a3, ... and low words a2;
 * a0 is moved on past them.
 */
gather:
    vsetivli zero, 16, e64, m8, ta, ma
    vid.v v16
    li   t0, 32
    vmul.vx v16, v16, a3
    vadd.vx v16, v16, a0
    vsll.vx v16, v16, t0
    slli t1, a2, 1               /* the low word, zero-extended */
    srli t1, t1, 1
    vor.vx v16, v16, t1
    slli t1, a3, 4
    add  a0, a0, t1
    vmv.v.i v8, 0
    ret

/* All 128 entries: index at bits 51:45, which are 19:13 of the high word. */
.macro ENTRIES acc, hi, step, insn
    li   a0, \hi
    li   a3, \step
    li   s0, 8
2:  jal  gather
    \insn v8, v16
    FOLD \acc
    addi s0, s0, -1
    bnez s0, 2b
.endm

/*
 * The conversions. Doubles at every exponent from 0x3FC to 0x43F and round a
 * single's ends -- 0x36A to 0x381, 0x47C to 0x480 -- and their fractions 0,
 * half of what is lost with one more or less, and all ones.
 */
convert:
    vsetivli zero, 16, e64, m8, ta, ma
    vfcvt.x.f.v v8, v16
    FOLD s6
    vfcvt.xu.f.v v8, v16
    FOLD s6
    vsetivli zero, 16, e32, m4, ta, ma
    vfncvt.x.f.w v8, v16
    FOLD s6
    vfncvt.xu.f.w v8, v16
    FOLD s6
    vfncvt.f.f.w v8, v16
    FOLD s8
    vfncvt.f.f.w v24, v16        /* and back up from what it gave */
    vfwcvt.x.f.v v8, v24
    FOLD s8
    vfwcvt.xu.f.v v8, v24
    FOLD s8
    beqz s11, 1f                 /* those that ask nothing of frm, once */
    ret
1:  vfncvt.rtz.x.f.w v8, v16
    FOLD s6
    vfncvt.rtz.xu.f.w v8, v16
    FOLD s6
    vfwcvt.f.f.v v8, v24
    FOLD s8
    vfwcvt.rtz.x.f.v v8, v24
    FOLD s8
    vfwcvt.rtz.xu.f.v v8, v24
    FOLD s8
    vfncvt.rod.f.f.w v8, v16
    FOLD s8
    vsetivli zero, 16, e64, m8, ta, ma
    vfcvt.rtz.x.f.v v8, v16
    FOLD s6
    vfcvt.rtz.xu.f.v v8, v16
    FOLD s6
    ret

start:
    li   a2, 0
/* --- s1 ------------------------------------------------------------- */
    ENTRIES s1, 0x3FF00000, 0x2000, vfrec7.v
    ENTRIES s1, 0x8C800000, 0x2000, vfrec7.v
/* --- s2 ------------------------------------------------------------- */
    ENTRIES s2, 0x7FC00000, 0x2000, vfrec7.v
    ENTRIES s2, 0x7FD00000, 0x2000, vfrec7.v
    ENTRIES s2, 0xFFE00000, 0x2000, vfrec7.v
/* --- s3: 0x00080000 is half the smallest normal, 0x00020000 too small - */
    li   s11, 4
3:  csrw frm, s11
    ENTRIES s3, 0x00000001, 0x2001, vfrec7.v
    ENTRIES s3, 0x80000001, 0x2001, vfrec7.v
    addi s11, s11, -1
    bgez s11, 3b
    csrwi frm, 0
/* --- s4: two exponents a run, so the parity is the index's top bit ---- */
    ENTRIES s4, 0x3FE00000, 0x4000, vfrsqrt7.v
    ENTRIES s4, 0x64000000, 0x4000, vfrsqrt7.v
/* --- s5 ------------------------------------------------------------- */
    ENTRIES s5, 0x00000001, 0x2001, vfrsqrt7.v
    li   a2, 0x40000001
    li   a0, 0                   /* and with nothing in the high word */
    li   a3, 0
    jal  gather
    vfrsqrt7.v v8, v16
    FOLD s5
    vfrec7.v v8, v16
    FOLD s5
    li   a2, 0
    ENTRIES s5, 0x80000001, 0x2001, vfrsqrt7.v

/* --- s6, s8 --------------------------------------------------------- */
    li   s11, 4
4:  csrw frm, s11
    la   s0, dtab
5:  lw   a0, 0(s0)
    lw   a2, 4(s0)
    li   a3, 0x00100000          /* one exponent a step */
    jal  gather
    jal  convert
    li   t0, 0x80000000          /* and below zero */
    vsetivli zero, 16, e64, m8, ta, ma
    vfneg.v v16, v16
    jal  convert
    addi s0, s0, 8
    la   t0, dend
    beq  s0, t0, 6f
    j    5b
6:
/* --- s7: 2^n - 1, 2^n and 2^n + 1, and each with its top 24 or 53 bits - */
    li   s10, 0
7:  vsetivli zero, 16, e64, m8, ta, ma
    vid.v v16
    vadd.vx v16, v16, s10
    li   t0, 1
    vmv.v.x v24, t0
    vsll.vv v24, v24, v16        /* 2^n */
    la   s0, addend
8:  lw   t1, 0(s0)
    vadd.vx v16, v24, t1
    lw   t1, 4(s0)
    vsrl.vx v8, v24, t1          /* and a bit lower down */
    vadd.vv v16, v16, v8
    vfcvt.f.x.v v8, v16
    FOLD s7
    vfcvt.f.xu.v v8, v16
    FOLD s7
    vsetivli zero, 16, e32, m4, ta, ma
    vfncvt.f.x.w v8, v16
    FOLD s7
    vfncvt.f.xu.w v8, v16
    FOLD s7
    vfwcvt.f.x.v v8, v16
    FOLD s7
    vfwcvt.f.xu.v v8, v16
    FOLD s7
    vsetivli zero, 16, e64, m8, ta, ma
    addi s0, s0, 8
    la   t0, aend
    beq  s0, t0, 9f
    j    8b
9:  addi s10, s10, 16
    li   t0, 64
    beq  s10, t0, 10f
    j    7b
10: addi s11, s11, -1
    bltz s11, 11f
    j    4b
11:
    li   a1, 9
    la   t0, tohost
    li   t1, 1
    sw   t1, 0(t0)
12: j    12b

    .data
    .align 6
    .globl tohost
tohost: .quad 0
    .globl fromhost
fromhost: .quad 0
    .align 6
/* A high word, whose exponent goes up by one an element, and a low one,
 * whose top bit gather leaves out. */
dtab:
    .word 0x3FC00000, 0, 0x3FCFFFFF, 0x7FFFFFFF, 0x3FD80000, 1
    .word 0x40C00000, 0, 0x40CFFFFF, 0x7FFFFFFF, 0x40C80000, 0x00200000
    .word 0x41C00000, 0, 0x41CFFFFF, 0x7FFFFFFF, 0x41C80000, 0x00200000
    .word 0x42C00000, 0, 0x42CFFFFF, 0x7FFFFFFF, 0x42CFFFFF, 0x00000001
    .word 0x43C00000, 0, 0x43CFFFFF, 0x7FFFFFFF, 0x43CFFFFF, 0x7FFFF800
    .word 0x36800000, 0, 0x368FFFFF, 0x7FFFFFFF, 0x36880000, 1
    .word 0x37600000, 0, 0x376FFFFF, 0x7FFFFFFF, 0x376FFFFF, 0x30000000
    .word 0x47700000, 0, 0x477FFFFF, 0x7FFFFFFF, 0x477FFFFF, 0x60000000
    .word 0x38000000, 0x10000000, 0x38000000, 0x30000000, 0x38000000, 0x10000001
    .word 0x7F100000, 0, 0x7F180000, 1, 0x00000000, 1
dend:
addend: /* what is added to 2^n, and how far down another bit is */
    .word 0, 64, -1, 64, 1, 64, 0, 24, 1, 24, 0, 53, 0, 54, 1, 54, -1, 1
aend:
    .align 6
vbuf:
    .space 128
