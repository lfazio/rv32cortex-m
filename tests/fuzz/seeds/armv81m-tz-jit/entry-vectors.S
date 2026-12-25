/*
 * What GCC wraps a gate's function in on ARMv8.1-M, called from Non-secure
 * vector code six times: FPCXT_NS kept, the function's own vectors, the
 * registers cleared by VSCCLRM and CLRM, FPCXT_NS back. For the
 * configurations that start Non-secure with a gate at 128 (fuzz.sh's NSA).
 */
    .syntax unified
    .thumb
    movs    r7, #6
    vmov.i32 q0, #1
1:  vadd.i32 q0, q0, q1
    push    {r4, r7}
    bl      gate
    vadd.i32 q2, q0, q1
    vmov    r2, s0
    add     r8, r8, r2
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
    vstr    fpcxtns, [sp, #-4]!
    push    {r4, lr}
    vmov.i32 q0, #3
    vadd.i32 q1, q0, q0
    vmul.i32 q0, q1, q1
    vmov    r0, s0
    pop     {r4, lr}
    vscclrm {s0-s15, vpr}
    clrm    {r1, r2, r3, ip, apsr}
    vldr    fpcxtns, [sp], #4
    bxns    lr
