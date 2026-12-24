/* SPDX-License-Identifier: Apache-2.0 */
/*
 * stklim.S - the ways an instruction moves sp down, one function each, for
 * stklim.c; and the loop that calls one on the process stack under a limit.
 *
 * A way is: sp kept in r3, the instruction under test at `NAME_at`, r7
 * counting that it happened, and sp put back. A refused one has moved
 * nothing, and the handler sends it on to `NAME_out`. Each goes down by
 * more than the 32 bytes of an exception frame, so that a limit it breaks
 * still leaves room to report it.
 */
    .syntax unified
    .thumb
    .fpu    fpv5-sp-d16
    .text

    .macro  way name:req, insn:vararg
    .align  2
    .global \name, \name\()_at, \name\()_out
    .thumb_func
\name:
    mov     r3, sp
    sub     r2, r3, #128
    mov     r1, #128
\name\()_at:
    \insn
    adds    r7, r7, #1
    .thumb_func
\name\()_out:
    mov     sp, r3
    bx      lr
    .endm

    way w_push,  push    {r0-r11, lr}
    way w_push16, push   {r0-r7, lr}
    way w_stmdb, stmdb   sp!, {r0-r12, lr}
    way w_sub,   sub     sp, #128
    way w_subw,  subw    sp, sp, #130
    way w_subr,  sub     sp, sp, r1, lsl #0
    way w_mov,   mov     sp, r2
    way w_movw,  mov.w   sp, r2
    way w_str,   str     r0, [sp, #-128]!
    way w_strd,  strd    r0, r1, [sp, #-128]!
    way w_strp,  str     r0, [sp], #-128
    way w_vpush, vpush   {s0-s31}

/*
 * uint32_t stklim_run(void (*way)(void), uint32_t n, uint32_t limit,
 *                     uint32_t top)
 * The way n times from `top` with PSPLIM = limit; how often it happened.
 */
    .align  2
    .global stklim_run
    .thumb_func
stklim_run:
    push    {r4-r11, lr}
    mov     r4, r0
    mov     r5, r1
    movs    r0, #0
    msr     psplim, r0
    msr     psp, r3
    msr     psplim, r2
    mrs     r6, control
    orr     r0, r6, #2
    msr     control, r0
    isb
    movs    r7, #0
.Lloop:
    blx     r4
    subs    r5, r5, #1
    bne     .Lloop
    msr     control, r6
    isb
    movs    r0, #0
    msr     psplim, r0
    mov     r0, r7
    pop     {r4-r11, pc}

/* The frame is the process stack's; the C half looks at it. */
    .global HardFault_Handler
    .thumb_func
HardFault_Handler:
    mrs     r0, psp
    mov     r1, lr
    b       stklim_fault
