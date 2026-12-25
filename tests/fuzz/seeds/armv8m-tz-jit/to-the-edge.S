/*
 * Loads and stores that walk down through Non-secure RAM until the first of
 * them is a byte of Secure RAM: the window a translated block has must end
 * where the SAU's region does. r12 starts 384 bytes into what r0 to r12
 * point at, and the edge is among them (CFG_EDGE).
 */
    .syntax unified
    .thumb
    .arch armv8-m.main
    add     r8, r12, #2
    movs    r6, #0
1:  ldr     r1, [r12], #-4
    str     r6, [r12, #8]
    ldrh    r2, [r8], #-4
    adds    r6, r6, r1
    adds    r6, r6, r2
    b       1b
