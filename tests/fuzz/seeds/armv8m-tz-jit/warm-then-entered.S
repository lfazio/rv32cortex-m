/*
 * A Secure function run often enough to be translated, then branched to
 * from the Non-secure state: its address has a block, and must not run it.
 * Started Secure, split at 128.
 */
    .syntax unified
    .thumb
    .arch armv8-m.main
    movs    r7, #8
1:  bl      warm
    subs    r7, #1
    bne     1b
    adr     r3, outside
    bxns    r3
warm:
    adds    r0, #1
    eors    r0, r7
    bx      lr
    .org 128
outside:
    movs    r1, #1
    adr.w   r2, warm + 1
    bx      r2
