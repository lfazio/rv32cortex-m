/*
 * What says that a vector instruction needs no check, taken away in the
 * middle of a block: a store to FPCCR that starts lazy saving again, which
 * makes the next one an FP context's first, then one to CPACR, whose next
 * is refused.
 */
    .syntax unified
    .thumb
    movw    r5, #0xEF34         /* FPCCR */
    movt    r5, #0xE000
    movw    r6, #0xED88         /* CPACR */
    movt    r6, #0xE000
    movs    r4, #6
    ldr     r7, [r5]
    vadd.i32 q0, q0, q1
1:  vadd.i32 q0, q0, q1
    eor     r7, r7, #0x80000000 /* ASPEN */
    str     r7, [r5]
    vadd.i32 q2, q0, q1
    vmul.i32 q3, q2, q1
    mrs     r3, control         /* FPCA on again, or not */
    add     r8, r8, r3
    movs    r2, #0
    msr     control, r2         /* FPCA off: the next one starts it */
    vadd.i8 q0, q0, q1
    subs    r4, #1
    bne     1b
    vadd.i32 q0, q0, q1
    str     r4, [r6]
    vadd.i32 q2, q0, q1
    bkpt    #0
