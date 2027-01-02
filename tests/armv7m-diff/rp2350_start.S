/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rp2350_start.S - the harness on the RP2350's first Cortex-M33.
 *
 * Loaded into SRAM through the probe and started there (run.py --board
 * rp2350): the flash, and whatever program it holds, is not touched.
 *
 * **The harness runs in the Non-secure state**, because the ARMv8-M core
 * this frontend models has no Security Extension, and Non-secure code on
 * a part that has one is as close to that as this silicon comes: the same
 * EXC_RETURN values (0xFFFFFFBC and its neighbours), one bank of every
 * register, faults and NMI taken where it can see them. What gives them
 * to it is AIRCR.BFHFNMINS; NSACR gives it the FPU, NVIC_ITNS the
 * interrupts and the SAU all of memory but the 2 KB this file starts in.
 *
 * Secure exceptions are a mistake in this file, not an answer. They end
 * in Secure_Fault, which leaves the reason where the probe reads it.
 */
    .syntax unified
    .cpu    cortex-m33
    .thumb

    .section .secure, "ax"
    .align  7
    .global secure_vectors
secure_vectors:
    .word   __secure_stack
    .word   Secure_Start + 1
    .rept   14
    .word   Secure_Fault + 1
    .endr

    .global Secure_Start
    .thumb_func
Secure_Start:
    ldr     r0, =__secure_stack
    msr     msp, r0
    ldr     r4, =0xE000ED00
    ldr     r0, =secure_vectors
    str     r0, [r4, #0x08]             /* VTOR */

    /* The other core's words to this one, which no reset takes away: one that is there,
       or the mark of one read too many, is an interrupt pending (25) in every answer. */
    ldr     r5, =0xD0000050             /* FIFO_ST; FIFO_RD two words on */
1:  ldr     r0, [r5]
    lsls    r0, r0, #31
    bpl     2f
    ldr     r0, [r5, #8]
    b       1b
2:  movs    r0, #0xFF
    str     r0, [r5]
    dsb
    ldr     r5, =0xE000E280             /* NVIC_ICPR0 */
    mov     r0, #-1
    str     r0, [r5]

#ifdef DIFF_SECURE
    /* The trace units' questions, which the Secure state alone may ask. */
    movs    r1, #0
    msr     msplim, r1
    msr     psplim, r1
    ldr     r0, =ns_vectors
    str     r0, [r4, #0x08]
    dsb
    isb
    ldr     r1, [r0]
    msr     msp, r1
    ldr     r0, [r0, #4]
    bx      r0
#endif

    /* The SAU: everything Non-secure on either side of .secure. */
    ldr     r5, =0xE000EDD0
    movs    r0, #0
    str     r0, [r5, #0x00]             /* SAU_CTRL */
    str     r0, [r5, #0x08]             /* SAU_RNR = 0 */
    str     r0, [r5, #0x0C]             /* RBAR: from 0 */
    ldr     r1, =0x1FFFFFE1
    str     r1, [r5, #0x10]             /* RLAR: to the SRAM, enabled */
    movs    r0, #1
    str     r0, [r5, #0x08]
    ldr     r1, =__secure_end
    str     r1, [r5, #0x0C]
    ldr     r1, =0xFFFFFFE1
    str     r1, [r5, #0x10]
    movs    r0, #2                      /* the rest of its regions, off */
    movs    r1, #0
1:  str     r0, [r5, #0x08]
    str     r1, [r5, #0x10]
    adds    r0, #1
    cmp     r0, #8
    bne     1b
    movs    r0, #1
    str     r0, [r5, #0x00]

    /* Faults, HardFault and NMI to the Non-secure state. */
    ldr     r0, =0x05FA2000
    str     r0, [r4, #0x0C]             /* AIRCR */
#ifdef DIFF_MONITOR
    /* DebugMonitor to it as well: DAUTHCTRL has it that the Secure state's is not
       allowed, whatever the part's pins say (DEMCR.SDME reads 0). */
    movs    r0, #1
    ldr     r5, =0xE000EE04
    str     r0, [r5]
#endif
    /* CP10 and CP11 to it, and no other coprocessor: the part's own
       (GPIO, DCP, RCP) would answer where another M33 has none. */
    movw    r0, #0x0C00
    str     r0, [r4, #0x8C]             /* NSACR */
    ldr     r5, =0xE000E380             /* NVIC_ITNS */
    mov     r0, #-1
    str     r0, [r5, #0]
    str     r0, [r5, #4]

    ldr     r0, =ns_vectors
    ldr     r5, =0xE002ED08
    str     r0, [r5]                    /* VTOR_NS */
    ldr     r1, [r0]
    msr     msp_ns, r1
    movs    r1, #0
    msr     control_ns, r1
    ldr     r0, [r0, #4]
    bic     r0, r0, #1                  /* bit 0 clear: Non-secure */
    dsb
    isb
    bxns    r0

    .thumb_func
Secure_Fault:
    ldr     r0, =secure_why
    ldr     r1, =0x5EC0FA17
    mrs     r2, ipsr
    ldr     r3, =0xE000ED00
    ldr     r4, [r3, #0x28]             /* CFSR  */
    ldr     r5, [r3, #0x2C]             /* HFSR  */
    ldr     r6, [r3, #0xE4]             /* SFSR  */
    ldr     r7, [r3, #0xE8]             /* SFAR  */
    stmia   r0!, {r1, r2, r4-r7}
    b       .

    .align  2
    .global secure_why
secure_why:
    .space  32
    .ltorg

/* ---- the Non-secure half: board_start.S, with nothing to copy ---- */

    .section .vectors, "a"
    .align  7
    .global ns_vectors
ns_vectors:
    .word   __stack_top
    .word   Reset_Handler + 1
    .rept   14
    .word   Fault_Handler + 1
    .endr

    .text
    .thumb_func
    .global Reset_Handler
Reset_Handler:
    ldr     r1, =__bss_start
    ldr     r2, =__bss_end
    movs    r3, #0
1:  cmp     r1, r2
    bhs     2f
    str     r3, [r1], #4
    b       1b
2:  ldr     r0, =0xE000ED88             /* CP10 and CP11 */
    ldr     r1, [r0]
    orr     r1, r1, #(0xF << 20)
    str     r1, [r0]
    dsb
    isb
    bl      board_init
    bl      main
    b       .

    .thumb_func
Fault_Handler:
    tst     lr, #4
    ite     eq
    mrseq   r0, msp
    mrsne   r0, psp
    mrs     r1, ipsr
    b       board_fault
