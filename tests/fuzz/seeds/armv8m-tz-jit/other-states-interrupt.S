/*
 * The Secure state enables and pends a Non-secure interrupt through the
 * other's registers (0xE002E000), masked there, and the Non-secure state
 * unmasks it in a loop.
 */
    .syntax unified
    .thumb
    .arch armv8-m.main
    movw    r0, #0xE100
    movt    r0, #0xE002
    movw    r1, #0x2020
    movs    r2, #1
    msr     PRIMASK_NS, r2
    str     r1, [r0]
    str.w   r1, [r0, #0x100]
    movs    r7, #6
    adr     r3, 1f
    bxns    r3
    .org 128
1:  adds    r6, r6, r7
    cmp     r7, #2
    bne     2f
    cpsie   i
2:  subs    r7, #1
    bne     1b
    bkpt    #0
