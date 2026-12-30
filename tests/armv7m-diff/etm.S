/* SPDX-License-Identifier: Apache-2.0 */
/*
 * etm.S - what etm.c has traced, and the piece that turns the ETM on and off
 * round it. All of it runs from where etm.c copies it, one address on the part and
 * on the emulator, so that a trace is compared byte for byte.
 *
 * No absolute address is in it, and nothing calls out of it but what is told to.
 */
    .syntax unified
    .thumb
    .text
    .balign 32
    .global etm_code
etm_code:

    /*
     * etm_trace(op, a, b, prgctlr): the ETM on, op(a, b), and the ETM off again.
     * r12 is free for op, and r4 to r7 are kept for it to use.
     */
    .thumb_func
    .global etm_trace
etm_trace:
    push    {r4, r5, r6, r7, r8, r9, r10, lr}
    mov     r8, r3
    mov     r9, r0
    mov     r0, r1
    mov     r1, r2
    movs    r2, #1
    str     r2, [r8]
    dsb
    isb
    blx     r9
    mvn     r3, #0          /* while what is waiting leaves by the pin */
    movs    r1, #3
    .rept   64
    udiv    r12, r3, r1
    sub     r3, r3, r12, lsr #31
    .endr
    movs    r2, #0
    dsb
    str     r2, [r8]
    dsb
    isb
    pop     {r4, r5, r6, r7, r8, r9, r10, pc}

    .macro  WAIT            /* nothing to trace, and room again on the pin */
    mvn     r3, #0
    movs    r1, #3
    .rept   32
    udiv    r12, r3, r1
    sub     r3, r3, r12, lsr #31
    .endr
    .endm

    .macro  OP name
    .balign 4
    .thumb_func
    .global etm_\name
etm_\name:
    .endm

    OP none
    bx      lr

    OP nops
    .rept 40
    nop
    .endr
    bx      lr

    OP loop                 /* r0 times */
1:  subs    r0, r0, #1
    bne     1b
    bx      lr

    OP bits                 /* a branch for each of 32 bits of r0, taken for a 1 */
    movs    r2, #32
1:  lsrs    r0, r0, #1
    bcs     2f
    nop
2:  subs    r2, r2, #1
    bne     1b
    bx      lr

    OP straight             /* the same, eight of them and no loop */
    .rept 8
    lsrs    r0, r0, #1
    bcs     1f
    nop
1:
    .endr
    bx      lr

    OP leaf
    bx      lr

    OP calls                /* four calls, near and direct */
    mov     r10, lr
    bl      etm_leaf
    bl      etm_leaf
    nop
    bl      etm_leaf
    bl      etm_nested
    bx      r10

    OP nested
    push    {r4, lr}
    bl      etm_leaf
    pop     {r4, pc}

    OP deep                 /* r0 calls inside one another */
    push    {r4, lr}
    subs    r0, r0, #1
    beq     1f
    bl      etm_deep
1:  pop     {r4, pc}

    OP reg                  /* r0 times to r1, by a register */
    mov     r10, lr
    mov     r4, r0
    mov     r5, r1
1:  blx     r5
    subs    r4, r4, #1
    bne     1b
    bx      r10

    OP two                  /* r0 and r1 by turns, twice */
    mov     r10, lr
    mov     r4, r0
    mov     r5, r1
    blx     r4
    blx     r5
    blx     r4
    blx     r5
    bx      r10

    OP it                   /* instructions that are not done */
    cmp     r0, r1
    ite     eq
    addeq   r2, r2, #1
    subne   r2, r2, #1
    it      ne
    ldrne   r3, [sp]
    it      eq
    streq   r3, [sp, #-4]
    it      eq
    bxeq    lr              /* r0 == r1: this one */
    nop
    bx      lr

    OP cbz
    cbz     r0, 1f
    nop
1:  cbnz    r0, 2f
    nop
2:  bx      lr

    OP barriers
    nop
    isb
    nop
    dsb
    dmb
    nop
    isb
    isb
    bx      lr

    OP table                /* tbb by r0 */
    tbb     [pc, r0]
9:  .byte   (1f - 9b) / 2, (2f - 9b) / 2, (3f - 9b) / 2, 0
1:  nop
2:  nop
3:  nop
    bx      lr

    OP loads                /* the pc by a load, and by a pop of several */
    adr     r2, 1f
    orr     r2, r2, #1
    push    {r2}
    ldr     pc, [sp], #4
    nop
    .balign 4
1:  adr     r2, 2f
    orr     r2, r2, #1
    push    {r2, r3}
    ldr     r3, [sp]
    str     r3, [sp, #4]
    pop     {r3, pc}
    .balign 4
2:  b       3f
    nop
3:  b.w     4f
    nop
4:  bx      lr

    OP memory               /* loads and stores, which are not to be seen */
    push    {r0, r1}
    ldr     r2, [sp]
    str     r2, [sp, #4]
    ldmia   sp, {r2, r3}
    pop     {r0, r1}
    bx      lr

    OP svc
    nop
    svc     #0
    nop
    bx      lr

    OP svcs
    svc     #0
    svc     #0
    nop
    bx      lr

    OP pend                 /* r1 to r0: an exception pended, and then let in */
    cpsid   i
    str     r1, [r0]
    dsb
    cpsie   i
    isb
    nop
    bx      lr

    OP pend_loop            /* the same, and the code goes on in a loop */
    cpsid   i
    str     r1, [r0]
    dsb
    cpsie   i
    isb
    movs    r2, #3
1:  subs    r2, r2, #1
    bne     1b
    bx      lr

    OP undefined
    nop
    udf.w   #0
    nop
    bx      lr

    OP badload              /* a load that faults, of what is in r0 */
    nop
    ldr.w   r2, [r0]
    nop
    bx      lr

    OP branch_fault         /* to r0, where there is nothing to be fetched */
    mov     r7, lr
    blx     r0
    bx      r7

    OP sleep
    sev
    wfe
    nop
    bx      lr

    OP jumps                /* the pc written by each instruction that can */
    adr     r2, 1f
    mov     pc, r2
    nop
    .balign 4
1:  movs    r3, #2          /* two halfwords past the pc, which is 4 ahead */
    add     pc, r3
    nop
    nop
    nop
    adr     r2, 2f
    orr     r2, r2, #1
    push    {r2, r3}
    ldmia   sp!, {r2}
    str     r2, [sp]
    mov     r3, sp
    ldmia.w r3, {pc}
    nop
    .balign 4
2:  adr     r2, 3f
    orr     r2, r2, #1
    str     r2, [sp]
    mov     r3, sp
    movs    r2, #0
    ldr.w   pc, [r3, r2, lsl #2]
    nop
    .balign 4
3:  adr     r2, 4f
    orr     r2, r2, #1
    str     r2, [sp]
    ldr.w   pc, [sp], #4
    nop
    .balign 4
4:  bx      lr

    OP it_branches          /* the last of a block, taken for r0 == r1 */
    push    {r4, lr}
    cmp     r0, r1
    it      eq
    beq.n   1f
    nop
1:  itt     eq
    addeq   r2, r2, #1
    bleq    etm_leaf
    cmp     r0, r1
    it      eq
    popeq   {r4, pc}
    itt     ne
    movne   r2, #1
    popne   {r4, pc}

    OP it_svc               /* and one that is not made, or is */
    cmp     r0, r1
    it      eq
    svceq   #0
    nop
    bx      lr

    OP it_isb
    cmp     r0, r1
    it      eq
    isbeq
    nop
    bx      lr

    OP conds                /* every kind of one, done and not */
    push    {r2, r3}
    cmp     r0, r1
    itete   eq
    ldreq   r2, [sp]
    ldrne   r2, [sp]
    streq   r2, [sp, #4]
    strne   r2, [sp, #4]
    ittee   ne
    addne   r2, r2, r2
    mulne   r2, r2, r2
    ldrdeq  r2, r3, [sp]
    moveq   r2, #0
    add     sp, sp, #8
    bx      lr

    OP over                 /* a stretch of code at r0 between two branches */
    push    {r4, lr}
    movs    r2, #3
    b       1f
1:  blx     r0
    pop     {r4, pc}

    OP one                  /* an instruction that t_kinds puts in, and is not made */
    cmp     r0, r1
    it      eq
    .global etm_one_insn
etm_one_insn:
    nop
    nop
    nop
    bx      lr

    OP flags                /* three conditions, put in, under each of the flags */
    push    {r4}
    movs    r2, #0
1:  lsl     r3, r2, #28
    msr     apsr_nzcvq, r3
    .global etm_flags_it
etm_flags_it:
    it      eq
    addeq   r4, r4, r4
    .global etm_flags_b
etm_flags_b:
    .hword  0xD0FF          /* beq to the next */
    .global etm_flags_w
etm_flags_w:
    .hword  0xF000, 0x8000  /* beq.w to the next */
    adds    r2, #1
    cmp     r2, #16
    bne     1b
    pop     {r4}
    bx      lr

    OP plain                /* no condition, but of the kinds that have one */
    movs    r2, #1
    add     r2, r2, r2
    ldr     r3, [sp, #-8]
    cmp     r2, #2
    bne     1f
    nop
1:  bx      lr

    OP user                 /* a stretch without privilege, and back by a call */
    mrs     r3, control
    orr     r2, r3, #1
    msr     control, r2
    isb
    nop
    svc     #0
    nop
    isb
    bx      lr

    OP user_access          /* a load and a store of its own, of what is in r0 */
    mrs     r3, control
    orr     r2, r3, #1
    msr     control, r2
    isb
    ldr.w   r1, [r0]
    str.w   r1, [r0]
    svc     #0
    bx      lr

    OP into_user            /* the handler that gives it back */
    mrs     r1, control
    bic     r1, r1, #1
    msr     control, r1
    isb
    bx      lr

    OP unready              /* r0 = PRGCTLR: turned off and on with no barrier */
    movs    r1, #0
    movs    r2, #1
    nop
    str     r1, [r0]
    b       1f
    nop
1:  b       2f
    nop
2:  str     r2, [r0]
    b       3f
    nop
3:  b       4f
    nop
4:  bx      lr

    OP float                /* a register of the FPU's in a frame that is to be kept */
    vmov    s0, r0
    svc     #0
    vmov    r0, s0
    bx      lr

    OP uses_float           /* the handler that has it kept */
    vmov    s0, r0
    bx      lr

    OP uses_float_late      /* and one that has it later, behind a branch or two */
    nop
    b       1f
    nop
1:  nop
    vmov    s0, r0
    nop
    bx      lr

    OP svc_one              /* svc #1, which is no branch on a condition */
    svc     #1
    bx      lr

    OP always               /* branches that an IT makes always */
    .inst.n 0xBFE8          /* it al */
    b       1f
    nop
1:  .inst.n 0xBFE8
    bx      lr

    OP blocks               /* 16 of these are in a block at some place: a branch, */
    .rept 8                 /* and in the next blocks none                         */
    b       1f
1:  nop
    .endr
    .rept 40
    nop
    .endr
    bx      lr

    OP windows              /* a few of these: straight on, and branches made or not */
    movs    r2, #0
    nop
    nop
    nop
    bne     1f
    nop
1:  beq     1f
    nop
1:  nop
    nop
    nop
    nop
    cbnz    r2, 1f
    nop
1:  b       1f
    nop
1:  nop
    nop
    nop
    nop
    bx      lr

    OP far                  /* r0 times to r1 and back by a plain bx, 6 in 1 */
    push    {r4, r5, r6, lr}
    mov     r4, r0
    mov     r5, r1
1:  blx     r5
    blx     r5
    blx     r5
    blx     r5
    blx     r5
    blx     r5
    subs    r4, r4, #1
    bne     1b
    pop     {r4, r5, r6, pc}

    OP later                /* r1 to r0, once what the start said has left the pin */
    mov     r7, r0
    movs    r2, #60
    mvn     r3, #0
    movs    r6, #3
1:  .rept 24
    udiv    r12, r3, r6
    sub     r3, r3, r12, lsr #31
    .endr
    subs    r2, r2, #1
    bne     1b
    mov     r0, r1
    bx      r7

    OP slowly               /* r0 times: a call by a register, and time for it to leave */
    push    {r4, r5, r6, lr}
    mov     r4, r0
    mov     r5, r1
    mvn     r3, #0
    movs    r6, #3
1:  blx     r5
    movs    r2, #8
2:  .rept 8
    udiv    r12, r3, r6
    sub     r3, r3, r12, lsr #31
    .endr
    subs    r2, r2, #1
    bne     2b
    subs    r4, r4, #1
    bne     1b
    pop     {r4, r5, r6, pc}

    OP paced                /* r0 times round, each a while: bytes of 24 atoms */
    mvn     r3, #0
    movs    r1, #3
1:  udiv    r12, r3, r1
    sub     r3, r3, r12, lsr #31
    udiv    r12, r3, r1
    sub     r3, r3, r12, lsr #31
    subs    r0, r0, #1
    bne     1b
    bx      lr

    OP returned             /* a handler that goes where the function's return does */
    push    {r4, lr}
    bl      1f
    mrs     r3, ipsr
    cbz     r3, 2f
    bx      r2
1:  svc     #0
    bx      lr
2:  pop     {r4, pc}

    OP deeper               /* and the return stack after one that calls three deep */
    push    {r4, lr}
    bl      1f
    pop     {r4, pc}
1:  mov     r2, lr
    svc     #0
    bx      r2

    OP at_target            /* an exception where a direct branch goes */
    b       1f
    nop
1:  svc     #0
    b       2f
    nop
2:  udf.w   #0
    bx      lr

    OP not_target           /* one taken, and one behind a branch that is not */
    cmp     r0, r0
    beq     3f
    nop
3:  udf.w   #0
    bne     3b
    udf.w   #0
    bx      lr

    OP steps                /* 24 branches that are not taken: an N for each */
    cmp     r0, r0
    .rept 24
    bne     1f
    .endr
1:  bx      lr

    OP peek                 /* r0 = TRCSTATR: what it says, and what a write does */
    ldr     r2, [r0]
    str     r2, [r1]
    ldr     r2, [r0, #4]
    movw    r3, #0x1f19
    str     r3, [r0, #4]
    dsb
    ldr     r3, [r0, #4]
    str     r3, [r1, #4]
    str     r2, [r0, #4]
    dsb
    bx      lr

    /* Handlers. */
    OP pends_irq            /* another's, which is above what this one left */
    WAIT
    movw    r1, #0xE200
    movt    r1, #0xE000
    movs    r2, #0x80       /* the eighth */
    str     r2, [r1]
    dsb
    bx      lr

    OP to_lr
    mov     r2, lr
    ldr     r1, [sp, #20]
    bx      r1

    OP handler
    bx      lr

    OP busy                 /* a loop in one, and a call */
    push    {r4, lr}
    movs    r0, #3
1:  subs    r0, r0, #1
    bne     1b
    bl      etm_leaf
    pop     {r4, pc}

    OP step_over            /* a fault of an instruction of four bytes */
    ldr     r1, [sp, #24]
    adds    r1, r1, #4
    str     r1, [sp, #24]
    bx      lr

    OP to_caller            /* a fetch that failed: back to where lr says */
    ldr     r1, [sp, #20]
    bic     r1, r1, #1
    str     r1, [sp, #24]
    bx      lr

    OP nesting              /* the one that comes in the middle of this one */
    movw    r2, #0xED04
    movt    r2, #0xE000
    mov     r3, #0x04000000 /* SysTick, let in at one place */
    cpsid   i
    str     r3, [r2]
    dsb
    cpsie   i
    isb
    WAIT
    bx      lr

    OP pend_tail            /* another, which waits for this one's end */
    movw    r2, #0xED04
    movt    r2, #0xE000
    mov     r3, #0x04000000 /* SysTick */
    str     r3, [r2]
    dsb
    isb
    bx      lr

    .balign 4
    .global etm_code_end
etm_code_end:

#include "etm8.S"
