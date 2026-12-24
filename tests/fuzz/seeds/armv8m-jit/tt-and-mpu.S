/*
 * An MPU region of PMSAv8 over the first of the RAM, read-only, with the
 * default map behind it: TT and TTT asked about it and beside it, a store
 * beside it, and a store in it, which is refused.
 */
    .syntax unified
    .thumb
    movw    r8, #0xED90
    movt    r8, #0xE000
    movs    r0, #0
    str     r0, [r8, #8]        /* RNR */
    movw    r1, #0x2007         /* 0x2000_2000, shareable no, RO any, XN */
    movt    r1, #0x2000
    str     r1, [r8, #12]       /* RBAR */
    movw    r1, #0x2041         /* .. 0x2000_205F, attribute 0, on */
    movt    r1, #0x2000
    str     r1, [r8, #16]       /* RLAR */
    movs    r0, #5
    str     r0, [r8, #4]        /* CTRL: ENABLE, PRIVDEFENA */
    dsb
    isb
    movs    r4, #10
    movw    r5, #0x2000
    movt    r5, #0x2000
1:  tt      r6, r5
    ttt     r7, r5
    add     r3, r5, #0x60
    tt      r2, r3
    str     r6, [r3]
    ldr     r7, [r5, #4]
    adds    r6, r6, r7
    subs    r4, #1
    bne     1b
    str     r6, [r5, #0x5c]
    bkpt    #0
