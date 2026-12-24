/*
 * Tail-predicated loops of each size over lengths that leave a last turn
 * of some lanes, with lr written inside one, and what comes after them:
 * LTPSIZE back to 4.
 */
    .syntax unified
    .thumb
    movs    r4, #37
1:  mov     r8, r0
    mov     r9, r1
    dlstp.8 lr, r4
2:  vldrb.u8 q0, [r8], #16
    vadd.i8 q0, q0, q1
    vcmp.s8 ge, q0, q2
    vpsel   q3, q0, q1
    vstrb.8 q3, [r9], #16
    letp    lr, 2b
    vadd.i8 q4, q0, q1
    wlstp.16 lr, r4, 4f
3:  vldrh.u16 q1, [r8], #16
    vmla.s16 q2, q1, r4
    vaddva.u16 r6, q1
    letp    lr, 3b
4:  dlstp.32 lr, r4
5:  vldrw.u32 q1, [r8], #16
    vcmp.u32 cs, q1, q0
    vstrw.32 q1, [r9], #16
    cmp     lr, #9
    it      eq
    moveq   lr, #3
    vadd.i32 q5, q5, q1
    letp    lr, 5b
    /* lr by each kind of instruction that is not one of ARMv7-M's, with a
     * vector instruction on both sides */
    vmov.i32 q6, #2
    dlstp.32 lr, r4
    vadd.i32 q0, q0, q1
    vmov.32 lr, q6[0]           /* two lanes from here */
    vadd.i32 q0, q0, q1
    csinc   lr, lr, lr, ne
    vadd.i32 q0, q0, q1
    vmsr    p0, r4
    vmrs    lr, p0
    vadd.i32 q0, q0, q1
    vaddv.u32 lr, q6
    vadd.i32 q0, q0, q1
    lctp
    subs    r4, #12
    bpl     1b
    bkpt    #0
