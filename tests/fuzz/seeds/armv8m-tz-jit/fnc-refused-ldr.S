/*
 * The same by an LDR to the pc that writes its base back, in warm code:
 * refused, sp has not moved. Started Non-secure, nothing called it.
 */
    .syntax unified
    .thumb
    .arch armv8-m.main
    movs    r7, #3
1:  bl      leaf
    subs    r7, #1
    bne     1b
    mvn     lr, #0x1000000
    bl      2f
2:  mvn     lr, #0x1000000
leaf:
    push    {lr}
    adds    r6, r6, r7
    ldr     pc, [sp], #4
