/*
 * And up: a word that starts inside the Non-secure region and ends past it.
 */
    .syntax unified
    .thumb
    .arch armv8-m.main
    movw    r3, #0x3BE2
    movt    r3, #0x2000
1:  str     r6, [r3]
    ldr     r1, [r3], #4
    adds    r6, r6, r1
    b       1b
