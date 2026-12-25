/* SPDX-License-Identifier: Apache-2.0 */
/*
 * n6_tz.S - what is in front of the Security Extension's suite on the
 * Nucleo-N657X0-Q: tz.S is the program, in both states, and this makes the
 * part one it can run on (run.py --board n6 --suite tz).
 *
 * The suite moves the attribution of its own memory about, so its memory
 * has to answer an access of either state at one address. The DTCM does
 * not: its gate unit takes a block to be one state's and gives the other
 * nothing -- measured, a Secure access to a block marked Non-secure reads
 * zero, writes nothing and says nothing unless DTGU_CTRL.DBFEN is set.
 * AXISRAM2 can: RISAF3 lets an access through if any region does, and two
 * lie over the whole of it here, one for each state.
 *
 * The IDAU makes an address Secure by its bit 28 and leaves the rest to the
 * SAU, so the suite is linked at the half that has it clear, 0x2410_0000,
 * and loaded through the other.
 */
    .syntax unified
    .cpu    cortex-m55
    .thumb
    .include "n6_part.inc"

    .section .part, "ax"
    .align  10
    .global g_pfnVectors                /* n6-load.sh starts from it */
g_pfnVectors:
    .word   part_stack
    .word   Part_Start + 1
    .rept   14
    .word   part_fault + 1
    .endr

    .global Part_Start
    .thumb_func
Part_Start:
    cpsid   i
    ldr     r0, =part_stack
    msr     msp, r0
    movs    r0, #0
    msr     msplim, r0                  /* the boot ROM has its own */
    msr     psplim, r0
    msr     psp, r0
    msr     psp_ns, r0
    msr     control, r0
    msr     basepri, r0
    msr     faultmask, r0
    isb
    ldr     r4, =0xE000ED00
    ldr     r0, =g_pfnVectors
    str     r0, [r4, #0x08]             /* VTOR */
    ldr     r0, [r4, #0x14]             /* CCR: no cache on, no prediction */
    bic     r0, r0, #(7 << 16)
    str     r0, [r4, #0x14]
    dsb
    isb

    /* RISAF3, regions 1 and 2: all of AXISRAM2, for each state, and first
       for the one this runs in. */
    ldr     r5, =0x56028000             /* RCC */
    mov     r0, #(1 << 14)
    ldr     r1, =0xA58
    str     r0, [r5, r1]                /* AHB3ENSR: RISAFENS */
    ldr     r0, [r5, r1]
    ldr     r6, =0x54028040             /* RISAF3_REG1, and REG2 after it */
    ldr     r7, =0x101                  /* CFGR: BREN and SEC; then BREN */
1:  movs    r0, #0
    str     r0, [r6, #0x04]             /* STARTR */
    ldr     r0, =0x000FFFFF
    str     r0, [r6, #0x08]             /* ENDR */
    ldr     r0, =0x00FF00FF
    str     r0, [r6, #0x0C]             /* CIDCFGR */
    str     r7, [r6, #0x00]
    adds    r6, #0x40
    subs    r7, r7, #0x100
    bhi     1b

    /* What a reset leaves as it is, and the boot ROM has used: the MPUs'
       regions, and the addresses of faults and of a lazy save, of each
       state. Zero, as in an emulator. */
    ldr     r5, =0xE000E000
    movs    r3, #2
    movs    r0, #0
2:  movs    r1, #15
3:  str     r1, [r5, #0xD98]            /* MPU_RNR */
    str     r0, [r5, #0xD9C]            /* MPU_RBAR */
    str     r0, [r5, #0xDA0]            /* MPU_RLAR */
    subs    r1, r1, #1
    bpl     3b
    str     r0, [r5, #0xD98]
    str     r0, [r5, #0xDC0]            /* MPU_MAIR0 */
    str     r0, [r5, #0xDC4]            /* MPU_MAIR1 */
    str     r0, [r5, #0xD34]            /* MMFAR */
    str     r0, [r5, #0xD38]            /* BFAR */
    str     r0, [r5, #0xDE8]            /* SFAR */
    str     r0, [r5, #0xF38]            /* FPCAR */
    add     r5, r5, #0x20000            /* the Non-secure state's */
    subs    r3, r3, #1
    bne     2b
    dsb

    n6_console

    ldr     r0, =Secure_Start
    orr     r0, r0, #1
    bx      r0

    .thumb_func
part_fault:
    mov     r0, sp
    mrs     r1, ipsr
    b       board_fault
    .ltorg
    .align  3
    .space  512
part_stack:
