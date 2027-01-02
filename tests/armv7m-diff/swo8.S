/* SPDX-License-Identifier: Apache-2.0 */
/*
 * swo8.S - what swo8.c has watched beside swo.S's: an M55's vectors, which only it is
 * asked. r0 is the address; q0 is what r1 says, and p0 what r2 does.
 */
    .syntax unified
    .arch   armv8.1-m.main
    .arch_extension mve
    .thumb
    .text

    .macro  OP name, insn:vararg
    .balign 4
    .thumb_func
    .global op_\name
op_\name:
    vdup.32 q0, r1
    vmsr    p0, r2
    nop
    \insn
    bx      lr
    .endm

    .macro  OPQ name, insn:vararg
    .balign 4
    .thumb_func
    .global op_\name
op_\name:
    vdup.32 q0, r1
    vmov    q1, q0
    vmov    q2, q0
    vmov    q3, q0
    vidup.u32 q4, r2, #8
    \insn
    bx      lr
    .endm

    .global swo8_ops
    .balign 32
swo8_ops:
    OP vldrw,    vldrw.u32 q0, [r0]
    OP vstrw,    vstrw.32  q0, [r0]
    OP vstrh,    vstrh.16  q0, [r0]
    OP vstrb,    vstrb.8   q0, [r0]
    OP vstrbw,   vstrb.32  q0, [r0]
    OP vldrhw,   vldrh.u32 q0, [r0]

    .macro  OPT name, insn:vararg
    .balign 4
    .thumb_func
    .global op_\name
op_\name:
    vdup.32 q0, r1
    vmsr    p0, r2
    vpst
    \insn
    bx      lr
    .endm

    OPT vstrwt,  vstrwt.32 q0, [r0]
    OPT vldrwt,  vldrwt.u32 q0, [r0]
    OPT vstrbt,  vstrbt.8  q0, [r0]

    /* Interleaved, and an address an element; r2 is nought. */
    OPQ vld20w,  vld20.32  {q0, q1}, [r0]
    OPQ vld21b,  vld21.8   {q0, q1}, [r0]
    OPQ vst20h,  vst20.16  {q0, q1}, [r0]
    OPQ vld40w,  vld40.32  {q0, q1, q2, q3}, [r0]
    OPQ vst43b,  vst43.8   {q0, q1, q2, q3}, [r0]
    OPQ gather,  vldrw.u32 q0, [r0, q4]
    OPQ scatter, vstrh.32  q0, [r0, q4]
    OPQ gatherd, vldrd.u64 q0, [r0, q4]

    .macro  ONE name, insn:vararg
    .balign 4
    .thumb_func
    .global op_\name
op_\name:
    \insn
    bx      lr
    .endm

    /* Of 32 bits, for a fault's handler to step over. */
    ONE ldrw,    ldr.w   r2, [r0]
    ONE strw,    str.w   r1, [r0]
    ONE stmdb4,  stmdb   r0, {r0, r1, r2, r3}
    ONE vldm4,   vldmia  r0, {s0, s1, s2, s3}
    ONE vstm3,   vstmia  r0, {s1, s2, s3}
    ONE vldm2d,  vldmia  r0, {d0, d1}
    ONE vstm2d,  vstmia  r0, {d0, d1}
    ONE ldm3w,   ldmia.w r0, {r1, r2, r3}

    /* A store that the monitor lets, one that it does not, and a table of branches
     * whose first byte is 0. */
    .balign 4
    .thumb_func
    .global op_strex
op_strex:
    ldrex   r2, [r0]
    strex   r3, r1, [r0]
    bx      lr
    .balign 4
    .thumb_func
    .global op_strexno
op_strexno:
    clrex
    strex   r3, r1, [r0]
    bx      lr
    .balign 4
    .thumb_func
    .global op_tbb
op_tbb:
    movs    r2, #0
    tbb     [r0, r2]
    bx      lr

    /* A frame with the FPU's registers, at r0; and a handler that uses them. */
    .balign 4
    .thumb_func
    .global op_svc_fp
op_svc_fp:
    mov     r3, sp
    mov     sp, r0
    vmov    s0, r1
    svc     #0
    mov     sp, r3
    bx      lr
    .balign 4
    .thumb_func
    .global swo8_float
swo8_float:
    vmov.f32 s1, s1
    bx      lr
    .balign 4
    .thumb_func
    .global swo8_waits          /* or what it loads is more than can be said in a row */
swo8_waits:
    .rept   32
    isb
    .endr
    bx      lr

    /* In front of a multiple of 256, across it and behind it. No two of these are
     * issued at once, or a range that one of them enters would have both. */
    .balign 256
    .space  246
    .thumb_func
    .global op_page
op_page:
    movs    r0, #1              /* f6 */
    isb                         /* f8 */
    movs    r1, #1              /* fc */
    isb                         /* fe */
    movs    r2, #1              /* 02 */
    isb                         /* 04 */
    movs    r3, #1              /* 08 */
    isb                         /* 0a */
    bx      lr                  /* 0e */

    /* One range: in it at once, one after the other, round and round, and back into it
     * from outside. */
    .balign 256
    .thumb_func
    .global op_stays
op_stays:
    isb                         /* 00 */
    movs    r0, #1              /* 04 */
    isb                         /* 06 */
    movs    r1, #7              /* 0a */
    isb                         /* 0c */
    sdiv    r2, r0, r1          /* 10 */
    isb                         /* 14 */
    bx      lr
    .balign 32
    .thumb_func
    .global op_round
op_round:
    movs    r0, #3              /* 20 */
    isb                         /* 22 */
1:  subs    r0, #1              /* 26 */
    isb                         /* 28 */
    bne     1b                  /* 2c */
    isb
    bx      lr
    .balign 32
    .thumb_func
    .global op_inout
op_inout:
    movs    r0, #3              /* 40 */
    isb                         /* 42 */
1:  subs    r0, #1              /* 46 */
    isb                         /* 48 */
    beq     2f                  /* 4c */
    isb                         /* 4e */
    b       1b                  /* 52 */
2:  isb
    bx      lr

    /*
     * One operation with a comparator that compares nothing but it: a value has no
     * address, and the harness has its own. r0 to r2 are the operation's, r3 is the
     * operation; then the comparator's DWT_FUNCTION, and what it is to be. Gives back
     * what was read of it.
     */
    .balign 4
    .thumb_func
    .global swo8_alone
swo8_alone:
    push    {r4, r5, r6, lr}
    ldrd    r5, r4, [sp, #16]
    mov     r12, r3
    str     r4, [r5]
    dsb
    isb
    ldr     r6, [r5]
    blx     r12
    dsb
    ldr     r0, [r5]
    movs    r1, #0
    str     r1, [r5]
    dsb
    pop     {r4, r5, r6, pc}
