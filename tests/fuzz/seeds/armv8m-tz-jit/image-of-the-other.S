/*
 * Reads of the Non-secure half of the image until a block has the image
 * inline, and then one of the Secure half: a SecureFault, which a window
 * over all of it would not raise. Started Non-secure, split at 128.
 */
    .syntax unified
    .thumb
    .arch armv8-m.main
    adr.w   r8, 2f
    movw    r7, #300
1:  ldr     r1, [r8]
    adds    r6, r6, r1
    subs    r7, #1
    bne     1b
    movs    r7, #3
    mov     r3, r8
1:  ldr     r1, [r3]
    adds    r6, r6, r1
    adds    r3, #64
    subs    r7, #1
    bne     1b
    bkpt    #0
    .balign 4
2:  .word   0x01234567
    .org 160
    .word   0x89ABCDEF
