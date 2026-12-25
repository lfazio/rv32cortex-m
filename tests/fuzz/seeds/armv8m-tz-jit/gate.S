/*
 * Non-secure code calling a gate ten times: SG and a branch in the 32 bytes
 * at +128, the function behind them, and BXNS back. For the configuration
 * that starts Non-secure with its split at 128 and a gate (fuzz.sh's NSA).
 */
    .syntax unified
    .thumb
    .arch armv8-m.main
    movs    r7, #10
    mov     r10, sp
1:  push    {r4, r7}
    mov     r0, r7
    bl      gate
    adds    r6, r6, r0
    pop     {r4, r7}
    subs    r7, #1
    bne     1b
    bkpt    #0
    .org 128
gate:
    sg
    b.w     inner
    .org 160
inner:
    push    {r4, lr}
    adds    r0, #3
    muls    r0, r0, r0
    str     r0, [sp, #-8]
    ldr     r4, [sp, #-8]
    adds    r0, r4, #1
    pop     {r4, lr}
    bxns    lr
