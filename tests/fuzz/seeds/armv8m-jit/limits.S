/*
 * The stack limit moved while blocks made under the last one are there to
 * be found: a loop that pushes under none, under one it does not meet,
 * then under one it does, where the UsageFault ends the run.
 */
    .syntax unified
    .thumb
    mrs     r6, msp
    movs    r5, #3
1:  movs    r4, #20
2:  push    {r0-r3}
    sub     sp, #16
    str     r4, [sp, #-8]!
    add     sp, #40
    subs    r4, #1
    bne     2b
    subs    r0, r6, r5, lsl #5  /* sp - 96, - 64, - 32 */
    msr     msplim, r0
    subs    r5, #1
    bpl     1b
    bkpt    #0
