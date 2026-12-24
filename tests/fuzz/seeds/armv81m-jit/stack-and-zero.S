/*
 * A vector stored and loaded by sp, by lr and by a register that moves, one
 * of them not aligned at the end; and compares with zr, on both sides of it.
 */
    .syntax unified
    .thumb
    movs    r4, #9
    mov     lr, r0
1:  vstrb.8 q0, [sp, #-16]
    vstrh.16 q1, [sp, #-34]
    vldrb.u8 q2, [sp, #-21]
    vstrw.32 q2, [lr], #20
    vldrw.u32 q3, [r1, #-8]!
    vmov.i32 q4, #0
    vcmp.i32 eq, q4, zr
    vmrs    r5, vpr
    vmov.i32 q4, #1
    vcmp.s32 gt, q4, zr
    vmrs    r2, vpr
    add     r7, r7, r5, lsl #1
    add     r7, r7, r2
    subs    r4, #1
    bne     1b
    add     lr, #2
    vldrw.u32 q3, [lr]
    bkpt    #0
