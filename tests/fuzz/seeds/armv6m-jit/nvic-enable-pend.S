/* An external interrupt enabled, prioritised and pended, then unmasked. */
    .syntax unified
    .thumb
    cpsid   i
    ldr     r0, =0xE000E100     /* NVIC_ISER */
    movs    r1, #0x20           /* IRQ 5 */
    str     r1, [r0]
    ldr     r2, =0xE000E404     /* NVIC_IPR1, a word as it must be */
    ldr     r3, =0x00008000
    str     r3, [r2]
    ldr     r4, [r2]
    ldr     r2, =0xE000E200     /* NVIC_ISPR */
    str     r1, [r2]
    ldr     r6, [r2]
    cpsie   i
    adds    r5, #1
    bkpt    #0
    .ltorg
