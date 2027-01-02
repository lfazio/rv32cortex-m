/*
 * The trace buffer turned on, moved, stopped by its watermark and turned off by
 * the program it traces, each in the middle of a block that has run before:
 * its registers are at r7, and with it off from the start, translated code is
 * what runs until the first STR.
 */
    .syntax unified
    .thumb
    movs    r3, #12
    movs    r0, #1
    lsls    r0, r0, #31         /* MASTER: on, 16 bytes */
    movs    r1, #0
1:  bl      f
    cmp     r3, #6
    bne     2f
    str     r0, [r7, #4]        /* on, in the middle of a loop */
    adds    r1, #1
2:  cmp     r3, #4
    bne     3f
    movs    r2, #64
    str     r2, [r7, #0]        /* somewhere else */
    adds    r2, #17             /* and a mark with AUTOSTOP, 16 bytes on */
    str     r2, [r7, #8]
3:  subs    r3, #1
    bne     1b
    str     r0, [r7, #4]
    bl      f
    movs    r0, #0
    str     r0, [r7, #4]        /* off */
    bl      f
    ldr     r4, [r7, #0]
    ldr     r5, [r7, #4]
    svc     #0
    .balign 4
f:  adds    r6, #1
    bx      lr
