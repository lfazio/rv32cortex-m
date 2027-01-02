/* SPDX-License-Identifier: Apache-2.0 */
/*
 * swo.S - the instructions that swo.c has watched: one function each, so that
 * the pc of an access is an offset from swo_ops, wherever the image put it.
 *
 * r0 is the address and r1 a value to store.
 */
    .syntax unified
    .thumb
    .text
#if __ARM_ARCH == 7
    .balign 32
#else
    .balign 256 /* whose pcs are also said by their low byte alone */
#endif
    .global swo_ops
swo_ops:

    .macro  OP name, args:vararg
    .balign 4
    .thumb_func
    .global op_\name
op_\name:
    \args
    bx      lr
    .endm

    OP ldr,      ldr   r2, [r0]
    OP ldrh,     ldrh  r2, [r0]
    OP ldrb,     ldrb  r2, [r0]
    OP str,      str   r1, [r0]
    OP strh,     strh  r1, [r0]
    OP strb,     strb  r1, [r0]
    OP ldrd,     ldrd  r2, r3, [r0]
    OP strd,     strd  r1, r0, [r0]
    OP ldm4,     ldmia r0, {r0, r1, r2, r3}
    OP stm4,     stmia r0, {r0, r1, r2, r3}
    OP ldm2,     ldmia r0, {r0, r1}
    OP ldm3,     ldmia r0, {r0, r1, r2}
    OP vldr,     vldr  s0, [r0]
    OP vldrd,    vldr  d0, [r0]
    OP vstrd,    vstr  d0, [r0]
    OP ldrex,    ldrex r2, [r0]
    OP pld,      pld   [r0]

    /* A load whose condition fails, which makes no access. */
    .balign 4
    .thumb_func
    .global op_ldrne
op_ldrne:
    cmp     r0, r0
    it      ne
    ldrne   r2, [r0]
    bx      lr

    .balign 4
    .thumb_func
    .global op_svc
op_svc:
    svc     #0
    bx      lr

    /* The same with the stack at r0: what an entry stores and a return loads. */
    .balign 4
    .thumb_func
    .global op_svc_at
op_svc_at:
    mrs     r3, control
    bic     r3, r3, #4          /* FPCA: a frame of eight words */
    msr     control, r3
    isb
    mov     r3, sp
    mov     sp, r0
    svc     #0
    mov     sp, r3
    bx      lr

    /*
     * A user's store and load; back by SVC, whose handler takes the privilege
     * again. A fault's handler steps over them, both being of 32 bits.
     */
    .balign 4
    .thumb_func
    .global op_user_str
op_user_str:
    mrs     r3, control
    orr     r3, r3, #1
    msr     control, r3
    isb
    str.w   r1, [r0]
    svc     #1
    bx      lr

    .balign 4
    .thumb_func
    .global op_user_ldr
op_user_ldr:
    mrs     r3, control
    orr     r3, r3, #1
    msr     control, r3
    isb
    ldr.w   r2, [r0]
    svc     #1
    bx      lr

    .balign 4
    .thumb_func
    .global swo_privileged
swo_privileged:
    mrs     r3, control
    bic     r3, r3, #1
    msr     control, r3
    isb
    bx      lr

    .balign 4
    .thumb_func
    .global swo_fault
swo_fault:
    ldr     r2, =swo_faults
    ldr     r3, [r2]
    adds    r3, r3, #1
    str     r3, [r2]
    ldr     r2, =0xE000ED28     /* CFSR: an imprecise one is of an instruction */
    ldr     r3, [r2]            /* that is over, and the next is to be done     */
    str     r3, [r2]
    tst     r3, #0x400
    bne     1f
    ldr     r3, [sp, #24]
    adds    r3, r3, #4
    str     r3, [sp, #24]
1:  bx      lr
    .ltorg

    /* PendSV's, which has NMI come in the middle of it. */
    .balign 4
    .thumb_func
    .global swo_nesting
swo_nesting:
    ldr     r3, =0xE000ED04
    mov     r2, #0x80000000
    str     r2, [r3]
    dsb
    isb
    bx      lr
    .ltorg

    /* A loop of three instructions, r0 times round it. */
    .balign 4
    .thumb_func
    .global op_loop
op_loop:
swo_loop:
    nop
    subs    r0, r0, #1
    bne     op_loop
    bx      lr

    .thumb_func
    .global swo_handler
swo_handler:
    bx      lr

    /* A handler that uses what its caller had in r0 and r1, from its first
     * instruction. */
    .balign 4
    .thumb_func
    .global swo_loading
swo_loading:
    ldr     r2, [r0]
    dsb                         /* or its value comes after the next one's pc */
    str     r1, [r0]
    bx      lr

    /* One access of the size named, that a fault's handler can step over. */
    .macro  ONE name, insn:vararg
    .balign 4
    .thumb_func
    .global \name
\name:
    \insn
    dsb
    bx      lr
    .endm

    ONE swo_get1, ldrb.w r0, [r0]
    ONE swo_get2, ldrh.w r0, [r0]
    ONE swo_put1, strb.w r1, [r0]
    ONE swo_put2, strh.w r1, [r0]
