/*
 * CCR_S.TRD, which refuses SG to Thread mode where a Secure function's
 * frame is still at the top of its process stack, and anywhere on the main
 * one: a gate that moves to the process stack and turns it on, is come back
 * to three times, and then leaves the word there that is refused. NSA.
 */
    .syntax unified
    .thumb
    movs    r7, #5
1:  mov     r0, r7
    bl      gate
    adds    r6, r6, r0
    subs    r7, #1
    bne     1b
    bkpt    #0
    .org 128
gate:
    sg
    b.w     inner
    .org 160
inner:
    cmp     r0, #5
    bne     2f
    mrs     r1, control
    orr     r1, r1, #2          /* SPSEL */
    msr     control, r1
    movw    r1, #0xED14         /* CCR */
    movt    r1, #0xE000
    ldr     r2, [r1]
    orr     r2, r2, #0x100000   /* TRD */
    str     r2, [r1]
    isb
2:  cmp     r0, #2
    bne     1f
    movw    r3, #0x125A         /* the integrity signature */
    movt    r3, #0xFEFA
    push    {r3, r4}            /* and not taken back */
1:  adds    r0, #3
    bxns    lr
