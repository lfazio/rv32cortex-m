/*
 * ARMv7-M's seed of this name, with what a Cortex-M0+ has: BX LR, POP {pc},
 * BLX and a MOV to the pc for the table's branch, each round a loop, so each
 * finds its target's block in the table the computed jumps use.
 */
    .syntax unified
    .thumb
    movs    r3, #24
1:  bl      f                   /* BX LR */
    adds    r1, #3
    bl      g                   /* POP {pc} */
    adds    r2, #5
    movs    r6, #1
    ands    r6, r3
    lsls    r6, r6, #2          /* each case is two instructions */
    adr     r0, .Lc0
    adds    r0, r0, r6
    mov     pc, r0
    .balign 4
.Lc0:
    adds    r7, #1
    b       2f
    adds    r7, #2
    nop
2:  adr     r0, h
    adds    r0, #1
    blx     r0
    subs    r3, #1
    bne     1b
    bkpt    #0
f:  adds    r4, #1
    bx      lr
g:  push    {r4, lr}
    adds    r5, #2
    pop     {r4, pc}
    .balign 4
h:  adds    r5, #3
    bx      lr
