/* SPDX-License-Identifier: Apache-2.0 */
/*
 * etm8.S - what etm8.h has traced: when an exception that is let in comes, the Security
 * Extension's calls, and ARMv8.1-M's loops. etm.S includes it, behind its own; each of
 * the two pieces is copied to a place of its own.
 */
    .balign 32
    .global etm_more_code
etm_more_code:

    /* An exception pended, r1 to r0, with PRIMASK set; and let in, with what each has
     * behind it. */
    .macro  LET name
    OP \name
    cpsid   i
    str     r1, [r0]
    dsb
    .endm

    LET let_nops
    cpsie   i
    .rept   6
    nop
    .endr
    bx      lr

    LET let_odd             /* the same from the other half of a word */
    nop
    cpsie   i
    .rept   6
    nop
    .endr
    bx      lr

    LET let_adds
    cpsie   i
    .rept   6
    adds    r2, r2, #1
    .endr
    bx      lr

    LET let_wide
    cpsie   i
    .rept   4
    add.w   r2, r2, #1
    .endr
    bx      lr

    LET let_loads
    cpsie   i
    .rept   4
    ldr     r2, [sp]
    .endr
    bx      lr

    LET let_dsb
    cpsie   i
    dsb
    nop
    nop
    bx      lr

    LET let_branch
    cpsie   i
    b       1f
    nop
1:  nop
    nop
    bx      lr

    LET let_return
    cpsie   i
    bx      lr

    LET let_late_isb
    cpsie   i
    nop
    nop
    isb
    nop
    bx      lr

    LET let_and_not         /* a window of nothing at all, and one of an instruction */
    cpsie   i
    cpsid   i
    nop
    nop
    cpsie   i
    nop
    cpsid   i
    nop
    nop
    cpsie   i
    nop
    nop
    bx      lr

    LET let_msr
    movs    r2, #0
    msr     primask, r2
    .rept   6
    nop
    .endr
    bx      lr

    LET let_msr_isb
    movs    r2, #0
    msr     primask, r2
    isb
    nop
    nop
    bx      lr

    LET let_svc             /* one that comes by itself */
    cpsie   i
    svc     #0
    nop
    bx      lr

    LET let_basepri         /* the same by another mask */
    movs    r2, #0x10
    msr     basepri, r2
    isb
    cpsie   i
    isb
    movs    r2, #0
    msr     basepri, r2
    .rept   6
    nop
    .endr
    bx      lr

    OP let_store            /* none, and what is pended is taken when it is seen */
    str     r1, [r0]
    .rept   12
    nop
    .endr
    bx      lr

    OP let_store_dsb
    str     r1, [r0]
    dsb
    .rept   6
    nop
    .endr
    bx      lr

    OP let_store_isb
    str     r1, [r0]
    dsb
    isb
    nop
    nop
    bx      lr

    OP let_store_only_isb
    str     r1, [r0]
    isb
    nop
    nop
    bx      lr

    OP look                 /* *r1 = *r0, or what was there if there is nothing */
    ldr.w   r2, [r0]
    str.w   r2, [r1]
    bx      lr

#if defined(__ARM_ARCH_8M_MAIN__) || defined(__ARM_ARCH_8_1M_MAIN__)
    OP ns_call              /* the other state's r0, with r1 for it */
    push    {r4, r5, r6, lr}
    mov     r4, r0
    mov     r0, r1
    blxns   r4
    nop
    pop     {r4, r5, r6, pc}

    OP ns_twice             /* and what the return stack has of ours round it */
    push    {r4, r5, r6, lr}
    mov     r4, r0
    mov     r0, r1
    bl      1f
    nop
    pop     {r4, r5, r6, pc}
1:  push    {r4, r5, r6, lr}
    blxns   r4
    pop     {r4, r5, r6, pc}

    OP step_ns              /* faults of the other state's: past four bytes */
    mrs     r1, msp_ns
    ldr     r2, [r1, #24]
    adds    r2, r2, #4
    str     r2, [r1, #24]
    bx      lr

    OP ns_to_caller         /* and to where its lr says */
    mrs     r1, msp_ns
    ldr     r2, [r1, #20]
    bic     r2, r2, #1
    str     r2, [r1, #24]
    bx      lr
    OP in_it                /* one that in-it.inc has, and is not made */
    push    {r4, r5, r6, r7, r8, r9, r10, r11, lr}
    mov     lr, r1          /* one turn, were it a loop's end */
    cmp     r0, r1
    it      eq
    .global etm_in_it_insn
etm_in_it_insn:
    nop
    nop
    nop                     /* still in the block, where the one before was refused */
    pop     {r4, r5, r6, r7, r8, r9, r10, r11, pc}
#endif

#ifdef DIFF_V81M
    .arch   armv8.1-m.main
    .arch_extension mve

    OP loop_dls             /* r0 times */
    push    {r4, lr}
    dls     lr, r0
1:  nop
    nop
    le      lr, 1b
    pop     {r4, pc}

    OP loop_wls
    push    {r4, lr}
    wls     lr, r0, 2f
1:  nop
    le      lr, 1b
2:  pop     {r4, pc}

    OP loop_wlstp           /* r0 words, four at a time */
    push    {r4, lr}
    wlstp.32 lr, r0, 2f
1:  nop
    letp    lr, 1b
2:  pop     {r4, pc}

    OP loop_dlstp
    push    {r4, lr}
    dlstp.8 lr, r0
1:  nop
    letp    lr, 1b
    pop     {r4, pc}

    OP loop_lctp            /* left from its middle */
    push    {r4, lr}
    dlstp.32 lr, r0
1:  cmp     r0, r1
    it      eq
    lctpeq
    nop
    letp    lr, 1b
    pop     {r4, pc}

    OP loop_ever            /* that no count ends */
1:  subs    r0, r0, #1
    beq     2f
    le      1b
2:  bx      lr

    OP loop_let             /* an exception in the middle of one, r1 to r0 */
    push    {r4, lr}
    movs    r2, #6
    dls     lr, r2
    movs    r3, #0
1:  cmp     lr, #3
    it      eq
    streq   r1, [r0]
    dsb
    isb
    le      lr, 1b
    pop     {r4, pc}

    OP loop_calls           /* a call in one: lr is kept beside it */
    push    {r4, r5, r6, lr}
    dls     lr, r0
1:  mov     r4, lr
    bl      2f
    mov     lr, r4
    le      lr, 1b
    pop     {r4, r5, r6, pc}
2:  bx      lr

    OP future               /* a branch told in advance, which may be made there */
    bf      1f, 2f
    nop
    nop
1:  b       2f
    nop
2:  nop
    bx      lr

    OP selects              /* what another has instead of an IT block */
    cmp     r0, r1
    csel    r2, r0, r1, eq
    csinc   r2, r0, r1, ne
    csneg   r2, r0, r1, gt
    bx      lr

    OP clears
    push    {r4, r5, r6, r7}
    clrm    {r2, r3, apsr}
    clrm    {r4, r5}
    pop     {r4, r5, r6, r7}
    bx      lr

    OP predicated           /* and what a vector has */
    vmov.i32 q0, #0
    vpt.i32 eq, q0, r0
    vaddt.i32 q0, q0, r1
    vpst
    vaddt.i32 q0, q0, r1
    bx      lr
    .cpu    cortex-m33
#endif

    .balign 4
    .global etm_more_end
etm_more_end:

    /* The Non-secure state's, and the way back in; for a place of theirs. */
    .balign 32
    .global etm_ns_code
etm_ns_code:

    OP ns_leaf
    nop
    bx      lr

    OP ns_calls             /* back by a pop */
    push    {r4, lr}
    bl      1f
    nop
    pop     {r4, pc}
1:  bx      lr

    OP ns_enter             /* by r0, the Secure state's */
    push    {r4, lr}
    blx     r0
    nop
    pop     {r4, pc}

    OP ns_enter_twice       /* the call kept by the return stack */
    push    {r4, r5, r6, lr}
    mov     r4, r0
    bl      1f
    bl      1f
    pop     {r4, r5, r6, pc}
1:  push    {r4, lr}
    blx     r4
    pop     {r4, pc}

    OP ns_svc
    nop
    svc     #0
    nop
    bx      lr

    OP ns_load              /* of what is in r0 */
    nop
    ldr.w   r2, [r0]
    nop
    bx      lr

    OP ns_branches
    cmp     r0, r0
    beq     1f
    nop
1:  bne     1b
    movs    r2, #3
1:  subs    r2, r2, #1
    bne     1b
    bx      lr

    OP ns_pends             /* r0's address, ours or theirs */
    movs    r1, #0x80
    str     r1, [r0]
    dsb
    isb
    nop
    bx      lr

    OP ns_handler
    bx      lr

    .balign 32
    .global etm_gate_code
etm_gate_code:
#if defined(__ARM_ARCH_8M_MAIN__) || defined(__ARM_ARCH_8_1M_MAIN__)
    OP gate
    sg
    nop
    bxns    lr

    OP gate_calls
    sg
    push    {r4, lr}
    bl      1f
    pop     {r4, lr}
    bxns    lr
    nop
1:  bx      lr
#endif

    .balign 32
    .global etm_ns_end
etm_ns_end:
