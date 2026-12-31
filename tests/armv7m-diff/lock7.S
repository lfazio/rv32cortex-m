/* SPDX-License-Identifier: Apache-2.0 */
/*
 * lock7.S - in front of lock.c on a core with one state, or in one of a
 * core's two (tz.S has it for both): in RAM, where the probe or the loader
 * puts it.
 */
    .syntax unified
    .thumb

    .section .s_vectors, "a"
    .align  9
    .global s_vectors
s_vectors:
    .word   __secure_stack
    .word   Secure_Start + 1
    .rept   66
    .word   s_entry + 1
    .endr

    .text
    .global Secure_Start
    .thumb_func
Secure_Start:
    cpsid   i
#if __ARM_ARCH >= 8 /* the N6's boot ROM has set its own */
    movs    r0, #0
    msr     msplim, r0
    msr     psplim, r0
#endif
    ldr     r0, =__secure_stack
    msr     msp, r0
    movs    r0, #0
    msr     control, r0
    msr     basepri, r0
    msr     faultmask, r0
    msr     apsr_nzcvq, r0
    isb
    ldr     r1, =__bss_start
    ldr     r2, =__bss_end
    movs    r3, #0
1:  cmp     r1, r2
    bhs     2f
    str     r3, [r1], #4
    b       1b
2:  ldr     r4, =0xE000ED00
    ldr     r1, [r4, #0x88]
    orr     r1, r1, #(0xF << 20)
    str     r1, [r4, #0x88]
    ldr     r0, =s_vectors
    str     r0, [r4, #0x08]
    dsb
    isb
    cpsie   i
    bl      main
    b       .

    .thumb_func
s_entry:
    stmdb   sp!, {r0-r12, lr}
    mov     r0, sp
    mrs     r1, apsr
    bl      s_hook
    b       .
