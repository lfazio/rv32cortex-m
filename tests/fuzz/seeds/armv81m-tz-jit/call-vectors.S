/*
 * And what it wraps a call the other way in: FPCXT_S and the callee's
 * registers, a lazy save that the Non-secure function's own vectors make,
 * VLLDM and FPCXT_S back, in the middle of a Secure vector loop. For the
 * configurations that start Secure with their split at 128 (SEC, TS).
 */
    .syntax unified
    .thumb
    movs    r7, #6
    mov     r6, r8              /* RAM of the Secure state's */
    vmov.i32 q0, #1
1:  vadd.i32 q0, q0, q1
    adr     r3, other
    vstr    fpcxts, [sp, #-8]!
    sub     sp, sp, #136
    vlstm   sp
    clrm    {r0, r1, r2, r4, r5, r8, r9, r10, r11, ip, apsr}
    blxns   r3
    vlldm   sp
    add     sp, sp, #136
    vldr    fpcxts, [sp], #8
    vadd.i32 q2, q0, q1
    vmov    r2, s2
    add     r6, r6, r2
    subs    r7, #1
    bne     1b
    bkpt    #0
    .org 128
other:
    vmov.i32 q0, #9
    vadd.i32 q1, q0, q0
    vmov    r0, s4
    bx      lr
