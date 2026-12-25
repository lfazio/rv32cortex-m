/*
 * A POP that returned three times and then has FNC_RETURN to load, with
 * nothing on the Secure stack that a BLXNS left: refused, and none of its
 * registers popped. Started Non-secure.
 */
    .syntax unified
    .thumb
    .arch armv8-m.main
    movs    r7, #3
1:  bl      leaf
    subs    r7, #1
    bne     1b
    movs    r4, #0x44
    movs    r5, #0x55
    mvn     lr, #0x1000000
    bl      2f
2:  mvn     lr, #0x1000000
leaf:
    push    {r4, r5, lr}
    movs    r4, #1
    movs    r5, #2
    adds    r6, r4, r5
    pop     {r4, r5, pc}
