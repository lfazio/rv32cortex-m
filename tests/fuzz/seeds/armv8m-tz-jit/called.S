/*
 * Secure code calling Non-secure functions, which return by a POP and by a
 * BX, six times each: FNC_RETURN in warm code, taken. For the configuration
 * that starts Secure with its split at 128 (fuzz.sh's SEC).
 */
    .syntax unified
    .thumb
    .arch armv8-m.main
    movs    r7, #6
1:  adr     r3, popped
    blxns   r3
    adds    r6, r6, r0
    adr     r3, branched
    blxns   r3
    adds    r6, r6, r0
    subs    r7, #1
    bne     1b
    bkpt    #0
    .org 128
popped:
    push    {r4, r5, lr}
    mov     r4, r7
    lsls    r0, r4, #2
    pop     {r4, r5, pc}
    .balign 4
branched:
    lsls    r0, r7, #3
    adds    r0, #5
    bx      lr
