/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tz_gate.S - what rp2350_start.S does before the harness starts, for an
 * image the harness is already in: run.py --behind-gate puts it in front
 * of an `emu.bin`, so that the answers a Cortex-M33 gave in its Non-secure
 * state are asked of `armv8m-tz` in *its* Non-secure state, and a
 * Cortex-M55's of `armv81m-tz`.
 *
 * All of memory is Non-secure but for the page this is in, which stands in
 * the last of the guest's flash.
 */
    .syntax unified
    .cpu    cortex-m33
    .thumb

    .section .secure, "ax"
    .align  7
secure_vectors:
    .word   0x20002000                  /* the harness has nothing there */
    .word   Secure_Start + 1
    .rept   14
    .word   Secure_Fault + 1
    .endr

    .global Secure_Start
    .thumb_func
Secure_Start:
    ldr     r4, =0xE000ED00
    ldr     r5, =0xE000EDD0             /* the SAU */
    movs    r0, #0
    str     r0, [r5, #0x08]
    str     r0, [r5, #0x0C]             /* from 0 ... */
    ldr     r1, =secure_vectors - 32 + 1
    str     r1, [r5, #0x10]
    movs    r0, #1
    str     r0, [r5, #0x08]
    ldr     r1, =__secure_end
    str     r1, [r5, #0x0C]             /* ...and from after this */
    ldr     r1, =0xFFFFFFE1
    str     r1, [r5, #0x10]
    movs    r0, #1
    str     r0, [r5, #0x00]

    ldr     r0, =0x05FA2000             /* faults and NMI to it */
    str     r0, [r4, #0x0C]
    movw    r0, #0x0C00                 /* and the FPU */
    str     r0, [r4, #0x8C]
    movs    r0, #1                      /* DAUTHCTRL: DebugMonitor as well */
    str     r0, [r4, #0x104]
    ldr     r5, =0xE000E380             /* and every interrupt there may be */
    mov     r0, #-1
    movs    r1, #16
1:  str     r0, [r5], #4
    subs    r1, r1, #1
    bne     1b

    ldr     r0, =0x08000000
    ldr     r5, =0xE002ED08
    str     r0, [r5]                    /* VTOR_NS */
    ldr     r1, [r0]
    cbnz    r1, 1f                      /* a zero is the loader's to fill */
    ldr     r1, =__ram_end              /* run.py's: the board's RAM */
1:  msr     msp_ns, r1
    movs    r1, #0
    msr     control_ns, r1
    ldr     r0, [r0, #4]
    bic     r0, r0, #1
    dsb
    isb
    bxns    r0

    /* A Secure exception is a mistake in this file. */
    .thumb_func
Secure_Fault:
    ldr     r0, =0x5EC0FA17
    bkpt    #0
    .ltorg
