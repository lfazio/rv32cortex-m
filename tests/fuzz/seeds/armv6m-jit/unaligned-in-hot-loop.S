/*
 * A load whose address is a byte further on each time round: aligned for
 * the first rounds, by which it is translated, and then not. ARMv6-M has
 * no unaligned access at all, so the inline load has to ask.
 */
    .syntax unified
    .thumb
    movs    r3, #0
    movs    r4, #12
1:  ldr     r5, [r2]
    adds    r3, r3, r5          /* flags, live into the frame */
    cmp     r4, #3
    bne     2f
    adds    r2, #1
2:  subs    r4, #1
    bne     1b
    bkpt    #0
