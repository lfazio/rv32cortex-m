/* PendSV pended under PRIMASK, unmasked by MSR on both backends. */
    .syntax unified
    .thumb
    cpsid   i
    ldr     r0, =0xE000ED04     /* ICSR */
    ldr     r1, =0x10000000     /* PENDSVSET */
    str     r1, [r0]
    ldr     r2, [r0]
    movs    r4, #0
    msr     primask, r4
    adds    r3, #1
    bkpt    #0
    .ltorg
