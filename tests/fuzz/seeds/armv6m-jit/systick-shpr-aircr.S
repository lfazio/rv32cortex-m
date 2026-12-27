/* SysTick programmed (its enable never lands), priorities, and a word that
 * no other size of access may stand for. */
    .syntax unified
    .thumb
    ldr     r0, =0xE000E010     /* SYST_CSR */
    ldr     r1, =0x100
    str     r1, [r0, #4]        /* RVR */
    movs    r2, #7
    str     r2, [r0]            /* ENABLE, TICKINT, CLKSOURCE */
    ldr     r3, [r0]
    ldr     r4, [r0, #8]        /* CVR */
    ldr     r5, =0xE000ED00
    ldr     r6, =0x80C00000
    str     r6, [r5, #0x20]     /* SHPR3: PendSV and SysTick */
    ldr     r7, [r5, #0x20]
    ldr     r6, =0x05FA0500
    str     r6, [r5, #12]       /* AIRCR, with no PRIGROUP in it */
    ldr     r6, [r5, #12]
    ldrh    r1, [r5, #12]       /* a fault, here */
    bkpt    #0
    .ltorg
