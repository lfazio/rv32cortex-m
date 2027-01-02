/* SPDX-License-Identifier: Apache-2.0 */
/*
 * dbg.S - what dbg.c asks a debug event of: every address that it prints is in here,
 * from `dbg_code` on, so that one image's is the other's.
 */
    .syntax unified
    .thumb

    .text
    .balign 1024
    .global dbg_code
dbg_code:

.macro FN name
    .balign 4
    .thumb_func
    .global \name
\name:
.endm
.macro AT name
    .global \name
\name:
.endm

/* Every exception's: its frame, EXC_RETURN and number to dbg.c. */
FN dbg_entry
    nop
1:  tst     lr, #4
    ite     eq
    mrseq   r0, msp
    mrsne   r0, psp
    mov     r1, lr
    mrs     r2, ipsr
    push    {r4, lr}
    bl      dbg_handler
    movs    r1, #0          /* what one behind it finds, and not the compiler's */
    pop     {r4, pc}

/* HardFault's: a breakpoint may be at the other's first. */
FN dbg_hard
    b       1b

/* r0: a question, r1: its address. What goes round for ever is brought to dbg_out. */
FN dbg_ask
    push    {r4-r11, lr}
    ldr     r2, =dbg_sp
    str     sp, [r2]
    mov     r2, r0
    mov     r0, r1
    movs    r1, #0
    blx     r2
    pop     {r4-r11, pc}
FN dbg_out
    ldr     r2, =dbg_sp
    ldr     sp, [r2]
    mvn     r0, #0
    pop     {r4-r11, pc}
    .ltorg

/* SVCall's where a step goes into it. */
FN dbg_tiny
    add     r12, r12, #1
AT dbg_tiny2
    bx      lr

/* A fault's, where the next instruction is two bytes on. */
FN dbg_tiny_skip
    ldr     r3, [sp, #24]
    adds    r3, #2
    str     r3, [sp, #24]
    bx      lr

/* One with a store at the r0 of the code that it interrupts. */
FN dbg_storing
    ldr     r0, [sp]
AT dbg_store_a
    str     r0, [r0]
    dsb
    isb
    nop
    nop
    bx      lr

/*
 * r0: an address, r1: what the instructions made add up to. Each function returns r1.
 */
FN q_line
    movs    r1, #0
    isb
    adds    r1, #1
AT q_line_a
    adds    r1, #2
AT q_line_w
    add.w   r1, r1, #4
AT q_line_b
    adds    r1, #8
    adds    r1, #16
    adds    r1, #32
    adds    r1, #64
    adds    r1, #128
    isb
    mov     r0, r1
    bx      lr

FN q_bkpt
    movs    r1, #0
    isb
    adds    r1, #1
AT q_bkpt_a
    bkpt    #7
    adds    r1, #2
    adds    r1, #4
    isb
    mov     r0, r1
    bx      lr

/* BKPT is made whatever the condition (A7.7.17). */
FN q_bkpt_it
    movs    r1, #0
    isb
    cmp     r1, #1
    ittt    eq
    addeq   r1, #1
AT q_bkpt_it_a
    bkpt    #7
    addeq   r1, #2
    adds    r1, #4
    isb
    mov     r0, r1
    bx      lr

FN q_it
    movs    r1, #0
    isb
    cmp     r1, #0
AT q_it_i
    itete   eq
AT q_it_a
    addeq   r1, #1
AT q_it_b
    addne   r1, #2
AT q_it_c
    addeq   r1, #4
AT q_it_d
    addne   r1, #8
    adds    r1, #16
    isb
    mov     r0, r1
    bx      lr

FN q_svc
    movs    r1, #0
    isb
    adds    r1, #1
AT q_svc_a
    svc     #0
    adds    r1, #2
    adds    r1, #4
    isb
    mov     r0, r1
    bx      lr

FN q_udf
    movs    r1, #0
    isb
    adds    r1, #1
AT q_udf_a
    udf     #0
    adds    r1, #2
    adds    r1, #4
    isb
    mov     r0, r1
    bx      lr

FN q_branch
    push    {lr}
    movs    r1, #0
    isb
    adds    r1, #1
    b       1f
    adds    r1, #2
    .balign 16
1:
AT q_branch_a
    adds    r1, #4
    bl      2f
AT q_branch_b
    adds    r1, #8
    isb
    mov     r0, r1
    pop     {pc}
2:  adds    r1, #16
    bx      lr

/* A loop: twice round the same address. */
FN q_loop
    movs    r1, #0
    movs    r2, #3
    isb
1:
AT q_loop_a
    adds    r1, #1
    subs    r2, #1
    bne     1b
    isb
    mov     r0, r1
    bx      lr

/* Round for longer than a comparator of the cycles has been told to wait. */
FN q_spin
    movs    r1, #0
    movw    r2, #1000
    isb
AT q_spin_a
1:  subs    r2, #1
    bne     1b
    nop
    nop
    isb
    mov     r0, r1
    bx      lr

/* What a counter of instructions counts: twenty of them, and more behind. */
FN q_count
    movs    r1, #0
    isb
AT q_count_a
    .rept   160
    nop
    .endr
    isb
    mov     r0, r1
    bx      lr

/* The registers of a float in the frame of an SVC, or left for later. */
FN q_float
    vmov    s0, r0
    svc     #0
    movs    r0, #0
    bx      lr

/* Unprivileged, and back by an SVC whose handler is dbg_back. */
FN q_user
    movs    r0, #0
    movs    r1, #1
    mrs     r2, control
    orrs    r2, r1
    msr     control, r2
    isb
AT q_user_a
    bkpt    #8
    adds    r0, #1
AT q_user_b
    adds    r0, #2
    svc     #1
    bx      lr
FN dbg_back
    mrs     r2, control
    bic     r2, #1
    msr     control, r2
    isb
    bx      lr

/* The accesses, each with what a part may have done behind it in view. A watchpoint's
 * event is asynchronous, and comes when it comes (dbg.c, `access`). */
.macro AFTER
    adds    r1, #1
    adds    r1, #1
    adds    r1, #1
    adds    r1, #1
    adds    r1, #1
    adds    r1, #1
    adds    r1, #1
    adds    r1, #1
    adds    r1, #1
    adds    r1, #1
    adds    r1, #1
    adds    r1, #1
    adds    r1, #1
    adds    r1, #1
    adds    r1, #1
    adds    r1, #1
    dsb
    isb
    mov     r0, r1
    bx      lr
.endm

FN q_ldr
    movs    r1, #0
    dsb
    isb
AT q_ldr_a
    ldr     r2, [r0]
    AFTER
FN q_str
    movs    r1, #0
    dsb
    isb
AT q_str_a
    str     r0, [r0]
    AFTER
FN q_str_dsb
    movs    r1, #0
    dsb
    isb
AT q_str_dsb_a
    str     r0, [r0]
    dsb
    AFTER
FN q_ldr_dsb
    movs    r1, #0
    dsb
    isb
AT q_ldr_dsb_a
    ldr     r2, [r0]
    dsb
    isb
    AFTER
FN q_str_isb
    movs    r1, #0
    dsb
    isb
AT q_str_isb_a
    str     r0, [r0]
    dsb
    isb
    AFTER
FN q_ldm
    push    {r4, r5, r6}
    movs    r1, #0
    dsb
    isb
AT q_ldm_a
    ldm     r0, {r2, r3, r4, r5}
    adds    r1, #1
    adds    r1, #1
    adds    r1, #1
    adds    r1, #1
    dsb
    isb
    mov     r0, r1
    pop     {r4, r5, r6}
    bx      lr
FN q_stm
    movs    r1, #0
    movs    r2, #0
    movs    r3, #0
    dsb
    isb
AT q_stm_a
    stmia.w r0, {r1, r2, r3, r12}
    AFTER
/* Masked when it is made, and then not. */
FN q_str_masked
    movs    r1, #0
    cpsid   i
    dsb
    isb
    str     r0, [r0]
    dsb
    isb
    adds    r1, #1
    adds    r1, #1
AT q_str_masked_a
    cpsie   i
    isb
AT q_str_masked_b
    AFTER
/* A branch a pc's comparator is at, and what is behind it. */
FN q_pc
    movs    r1, #0
    dsb
    isb
    adds    r1, #1
AT q_pc_a
    adds    r1, #1
AT q_pc_b
    AFTER
/* ...alone between two barriers, where nothing is issued with it. */
FN q_pc_alone
    movs    r1, #0
    dsb
    isb
AT q_pc_alone_a
    adds    r1, #1
    isb
    AFTER

/* What is stepped through: the whole of an IT block, both ways of a branch, and back. */
FN q_step
    movs    r1, #0
    add.w   r1, r1, #1
    str     r1, [r0]
    ldr     r2, [r0]
    cmp     r1, #1
    itet    eq
    addeq   r1, #2
    addne   r1, #4
    addeq   r1, #8
    beq     1f
    adds    r1, #16
1:  bne     1b
    cbz     r2, 2f
    bl      2f
    mrs     r3, primask
    ldm     r0, {r2, r3}
    isb
    nop
    mov     r0, r1
    pop     {pc}
2:  adds    r1, #32
    bx      lr
FN q_stepped
    push    {lr}
    b       q_step

/* With each way there is of holding an exception off in it. */
FN q_step_mask
    movs    r1, #0
    nop
    cpsid   i
    isb
    adds    r1, #1
    adds    r1, #2
    cpsie   i
    isb
    adds    r1, #4
    adds    r1, #8
    adds    r1, #16
    mov     r0, r1
    bx      lr
FN q_step_svc
    movs    r1, #0
    nop
    svc     #0
    adds    r1, #1
    adds    r1, #2
    mov     r0, r1
    bx      lr
FN q_step_udf
    movs    r1, #0
    nop
    udf     #0
    adds    r1, #1
    adds    r1, #2
    mov     r0, r1
    bx      lr
FN q_step_bkpt
    movs    r1, #0
    nop
    bkpt    #1
    adds    r1, #1
    adds    r1, #2
    mov     r0, r1
    bx      lr
FN q_step_wfi
    movs    r1, #0
    sev
    wfe
    adds    r1, #1
    adds    r1, #2
    mov     r0, r1
    bx      lr
/* r0: NVIC_ISPR0, and the one that it sets. */
FN q_step_irq
    movs    r1, #0
    movs    r2, #1
    str     r2, [r0]
    dsb
    isb
    adds    r1, #1
    adds    r1, #2
    mov     r0, r1
    bx      lr
    .balign 4
