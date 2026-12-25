/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tz.S - the Security Extension's suite: start-up, every exception's entry
 * in both states, the gates, and the ways in and out of a context.
 */
    .syntax unified
    .cpu    cortex-m33
    .fpu    fpv5-sp-d16
    .thumb

/* ---- Secure ---- */

    .section .s_vectors, "ax"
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
    ldr     r0, =__secure_stack
    msr     msp, r0
    movs    r0, #0
    msr     apsr_nzcvqg, r0             /* Q is the last program's */
    ldr     r4, =0xE000ED00
    ldr     r0, =s_vectors
    str     r0, [r4, #0x08]             /* VTOR */
    ldr     r1, =__bss_start
    ldr     r2, =__bss_end
    movs    r3, #0
1:  cmp     r1, r2
    bhs     2f
    str     r3, [r1], #4
    b       1b
2:  ldr     r1, [r4, #0x88]             /* CPACR: CP10 and CP11 */
    orr     r1, r1, #(0xF << 20)
    str     r1, [r4, #0x88]
    dsb
    isb
    .weak   board_init
    bl      board_init
    bl      main
    b       .

    .thumb_func
s_entry:
    stmdb   sp!, {r0-r12, lr}
    mov     r0, sp
    mrs     r1, apsr
    bl      s_hook
    ldmia   sp!, {r0-r12, lr}
    bx      lr

/* A return that takes the wrong stack pops what is above it: this, and not
 * the frames of the code that is to go on after. */
    .equ    ROOM, 256
    .thumb_func
room:
    ldr     r3, =s_saved
    str     sp, [r3]
    ldr     r3, =0xF1F1F1F1
    movs    r2, #ROOM / 4
1:  str     r3, [sp, #-4]!
    subs    r2, r2, #1
    bne     1b
    bx      lr

/* void s_run(uint32_t pc, uint32_t psp): r0 to r12 and the flags from
 * s_in, on psp if there is one; back from s_back. */
    .global s_run
    .thumb_func
s_run:
    push    {r4-r11, lr}
    sub     sp, sp, #4
    bl      room
    cbz     r1, 1f
    msr     psp, r1
    mrs     r3, control
    orr     r3, r3, #2
    msr     control, r3
    isb
1:  mov     lr, r0
    ldr     r0, =s_in
    ldr     r1, [r0, #52]
    msr     apsr_nzcvqg, r1
    ldmia   r0, {r0-r12}
    bx      lr

    .global s_back
    .thumb_func
s_back:
    ldr     lr, =s_out
    stmia   lr!, {r0-r12}
    mov     r0, sp
    mrs     r1, xpsr
    mrs     r2, control
    stmia   lr!, {r0-r2}
    bic     r2, r2, #2
    msr     control, r2
    isb
    ldr     r0, =s_saved
    ldr     sp, [r0]
    add     sp, sp, #4
    pop     {r4-r11, pc}

    .global s_back_lr
    .thumb_func
s_back_lr:
    mov     r5, lr
    b       s_back

/* void ns_run(uint32_t pc): the same in the other state, whose stacks the
 * caller has set; back from ns_back. */
    .global ns_run
    .thumb_func
ns_run:
    push    {r4-r11, lr}
    sub     sp, sp, #4
    bl      room
    bic     lr, r0, #1
    ldr     r0, =ns_in
    ldr     r1, [r0, #52]
    msr     apsr_nzcvqg, r1
    ldmia   r0, {r0-r12}
    blxns   lr
    .global ns_returned
ns_returned:
    ldr     r0, =s_saved
    ldr     r0, [r0]
    mov     r1, sp                      /* what the return left of it */
    mov     sp, r0
    subs    r0, r1, r0
    adds    r0, #ROOM
    add     sp, sp, #4
    pop     {r4-r11, pc}

/* uint32_t call_ns(uint32_t fn, uint32_t arg): an ordinary call. */
    .global call_ns
    .thumb_func
call_ns:
    push    {r4-r11, lr}
    sub     sp, sp, #4
    bic     r4, r0, #1
    mov     r0, r1
    blxns   r4
    add     sp, sp, #4
    pop     {r4-r11, pc}

    .section .scode, "ax"               /* C's, as far as tz.h's place() */
    .global s_fp_read
    .thumb_func
s_fp_read:
    vstmia  r0!, {s0-s31}
    vmrs    r1, fpscr
    str     r1, [r0]
#ifdef TZ_V81M
    .inst.w 0xEEFC1A10                  /* vmrs r1, vpr */
    str     r1, [r0, #4]
#endif
    bx      lr

    .global s_fp_word
    .thumb_func
s_fp_word:
    vmov    s7, r0
    bx      lr

    .text
    .global s_fp_load
    .thumb_func
s_fp_load:
    b       fp_load_s

    .macro  fp_load name
    .thumb_func
\name:
    vmov    s0, r0
    .irp    n, 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    add     r1, r0, #\n
    vmov    s\n, r1
    .endr
    movw    r1, #0x0010                 /* IXC, and N of the flags */
    movt    r1, #0x8000
    vmsr    fpscr, r1
#ifdef TZ_V81M
    lsrs    r1, r0, #16
    orr     r1, r1, #0x3C
    .inst.w 0xEEEC1A10                  /* vmsr vpr, r1: no block, P0 */
#endif
    bx      lr
    .endm
    fp_load fp_load_s

    .global s_vlstm
    .thumb_func
s_vlstm:
    vlstm   r0
    bx      lr
    .global s_vlldm
    .thumb_func
s_vlldm:
    vlldm   r0
    bx      lr

/* The gates' other ends. */
    .thumb_func
gate_skip_s:
    mov     r1, sp
    push    {r4, lr}
    bl      s_gate_skip
    pop     {r4, lr}
    bxns    lr

    .thumb_func
gate_bail_s:
    movs    r0, #1
    bl      s_bail
    mvn     r0, #3                      /* 0xFFFFFFFC: a Non-secure one ends */
    bx      r0

    .thumb_func
gate_echo_s:
    mov     r1, lr
    push    {r4, lr}
    bl      s_gate_echo
    pop     {r4, lr}
    bxns    lr

    .bss
    .align  2
    .global s_saved, secure_why
s_saved:
    .space  4
secure_why:                             /* rp2350_start.S's */
    .space  24

/* ---- Non-secure Callable ---- */

    .section .nsc, "ax"
    .align  5
    .global gate_skip
    .thumb_func
gate_skip:
    sg
    b.w     gate_skip_s
    .global gate_bail
    .thumb_func
gate_bail:
    sg
    b.w     gate_bail_s
    .global gate_echo
    .thumb_func
gate_echo:
    sg
    b.w     gate_echo_s
    .align  3
    .global gate_not_sg
    .thumb_func
gate_not_sg:
    nop
    nop
    b.w     gate_echo_s
    .align  3
    nop
    .global gate_mid                    /* an SG at a halfword's address */
    .thumb_func
gate_mid:
    sg
    b.w     gate_echo_s
    .align  5

/* ---- Non-secure ---- */

    .section .ns_vectors, "ax"
    .align  9
    .global ns_vectors
ns_vectors:
    .word   0
    .rept   67
    .word   ns_entry + 1
    .endr

    .section .ns_text, "ax"
    .thumb_func
ns_entry:
    stmdb   sp!, {r0-r12, lr}
    mov     r0, sp
    mrs     r1, apsr
    bl      ns_hook
    ldmia   sp!, {r0-r12, lr}
    bx      lr

    .global ns_back
    .thumb_func
ns_back:
    ldr     lr, =ns_out
    stmia   lr!, {r0-r12}
    mov     r0, sp
    mrs     r1, xpsr
    mrs     r2, control
    stmia   lr!, {r0-r2}
    mvn     lr, #0x01000000             /* FNC_RETURN */
    bx      lr

    .global ns_back_lr
    .thumb_func
ns_back_lr:
    mov     r5, lr
    b       ns_back

    .global ns_fp_read
    .thumb_func
ns_fp_read:
    vstmia  r0!, {s0-s31}
    vmrs    r1, fpscr
    str     r1, [r0]
#ifdef TZ_V81M
    .inst.w 0xEEFC1A10                  /* vmrs r1, vpr */
    str     r1, [r0, #4]
#endif
    bx      lr

#ifdef TZ_V81M                          /* a bus error that comes when it does */
    .section .ns_code, "ax"
#endif
    .global ns_fp_word
    .thumb_func
ns_fp_word:
    vmov    s7, r0
#ifdef TZ_V81M
    dsb
#endif
    bx      lr
    .section .ns_text, "ax"

    .global ns_fp_load
    .thumb_func
ns_fp_load:
    b       fp_load_ns
    fp_load fp_load_ns
