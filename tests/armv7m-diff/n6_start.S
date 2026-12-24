/* SPDX-License-Identifier: Apache-2.0 */
/*
 * n6_start.S - the harness on the Nucleo-N657X0-Q's Cortex-M55.
 *
 * Loaded into AXISRAM2 by scripts/n6-load.sh, as the emulator's firmware
 * is; the part has no flash of its own to disturb. The boot ROM leaves the
 * core in the Secure state, and **the harness runs Non-secure**, for the
 * reason rp2350_start.S gives: the core modelled has no Security Extension.
 *
 * Three gates stand between Non-secure code and memory here, and each is
 * shut at reset: the SAU (the core's), RISAF3 (the part's, in front of
 * AXISRAM2) and the TCM gate units (the core's again, in front of the
 * DTCM the harness keeps its data in). The IDAU makes an address Secure by
 * its bit 28, so the same memory has two: this is linked and run at
 * 0x2419_0000 and loaded at 0x3419_0000 (n6.ld).
 */
    .syntax unified
    .cpu    cortex-m55
    .thumb

    .section .secure, "ax"
    .align  10
    .global g_pfnVectors                /* n6-load.sh starts from it */
g_pfnVectors:
    .word   __secure_stack
    .word   Secure_Start + 1
    .rept   5
    .word   Secure_Fault + 1
    .endr
    .word   SecureFault_Handler + 1
    .rept   8
    .word   Secure_Fault + 1
    .endr

    .global Secure_Start
    .thumb_func
Secure_Start:
    cpsid   i
    ldr     r0, =__secure_stack
    msr     msp, r0
    ldr     r4, =0xE000ED00
    ldr     r0, =g_pfnVectors
    str     r0, [r4, #0x08]             /* VTOR */

    /* RISAF3 region 1: from the harness to the end of AXISRAM2,
       Non-secure, read and written by the CPU's compartment. */
    ldr     r5, =0x56028000             /* RCC */
    mov     r0, #(1 << 14)
    ldr     r1, =0xA58
    str     r0, [r5, r1]                /* AHB3ENSR: RISAFENS */
    ldr     r0, [r5, r1]
    ldr     r6, =0x54028040             /* RISAF3_REG1 */
    ldr     r0, =__ns_offset
    str     r0, [r6, #0x04]             /* STARTR */
    ldr     r0, =0x000FFFFF
    str     r0, [r6, #0x08]             /* ENDR */
    ldr     r0, =0x00FF00FF
    str     r0, [r6, #0x0C]             /* CIDCFGR */
    movs    r0, #1
    str     r0, [r6, #0x00]             /* CFGR: BREN, SEC clear */

    /* The TCM gates: every block Non-secure. */
    mov     r0, #-1
    ldr     r6, =0xE001E510             /* ITGU_LUT, DTGU_LUT */
    ldr     r7, =0xE001E610
    movs    r1, #0
1:  str     r0, [r6, r1]
    str     r0, [r7, r1]
    adds    r1, #4
    cmp     r1, #64
    bne     1b

    /* The console: USART1 on PE5 and PE6, from the 64 MHz HSI. */
    ldr     r1, =0xA5C
    mov     r0, #(1 << 4)
    str     r0, [r5, r1]                /* AHB4ENSR: GPIOEENS */
    ldr     r0, [r5, r1]
    ldr     r1, =0xA6C
    mov     r0, #(1 << 4)
    str     r0, [r5, r1]                /* APB2ENSR: USART1ENS */
    ldr     r0, [r5, r1]
    ldr     r1, =0x174
    ldr     r0, [r5, r1]
    bic     r0, r0, #7
    orr     r0, r0, #6
    str     r0, [r5, r1]                /* CCIPR13: USART1SEL = HSI */
    ldr     r6, =0x56021000             /* GPIOE */
    ldr     r0, [r6, #0x00]
    bic     r0, r0, #(0xF << 10)
    orr     r0, r0, #(0xA << 10)
    str     r0, [r6, #0x00]             /* MODER: alternate */
    ldr     r0, [r6, #0x08]
    orr     r0, r0, #(0xF << 10)
    str     r0, [r6, #0x08]             /* OSPEEDR */
    ldr     r0, [r6, #0x20]
    bic     r0, r0, #(0xFF << 20)
    orr     r0, r0, #(0x77 << 20)
    str     r0, [r6, #0x20]             /* AFRL: 7 */

    /* The SAU: the Non-secure half of each 512 MB the harness reaches. */
    ldr     r5, =0xE000EDD0
    movs    r0, #0
    str     r0, [r5, #0x00]             /* SAU_CTRL */
    adr     r6, sau_table
2:  str     r0, [r5, #0x08]             /* SAU_RNR */
    ldrd    r1, r2, [r6], #8
    str     r1, [r5, #0x0C]             /* RBAR */
    str     r2, [r5, #0x10]             /* RLAR */
    adds    r0, #1
    cmp     r0, #8
    bne     2b
    movs    r0, #1
    str     r0, [r5, #0x00]

    /* Faults, HardFault and NMI to the Non-secure state. */
    ldr     r0, =0x05FA2000
    str     r0, [r4, #0x0C]             /* AIRCR */
    movw    r0, #0x0C00                 /* CP10 and CP11 to it */
    str     r0, [r4, #0x8C]             /* NSACR */
    ldr     r5, =0xE000E380             /* NVIC_ITNS */
    mov     r0, #-1
    movs    r1, #0
3:  str     r0, [r5, r1]
    adds    r1, #4
    cmp     r1, #32
    bne     3b

    ldr     r0, [r4, #0x24]             /* SHCSR: SecureFault enabled */
    orr     r0, r0, #(1 << 19)
    str     r0, [r4, #0x24]

    ldr     r0, =ns_vectors
    ldr     r5, =0xE002ED08
    str     r0, [r5]                    /* VTOR_NS */
    ldr     r1, [r0]
    msr     msp_ns, r1
    movs    r1, #0
    msr     control_ns, r1
    msr     primask_ns, r1
    msr     faultmask_ns, r1
    msr     basepri_ns, r1
    msr     msplim_ns, r1
    msr     psplim_ns, r1
    ldr     r0, [r0, #4]
    bic     r0, r0, #1                  /* bit 0 clear: Non-secure */
    dsb
    isb
    cpsie   i
    bxns    r0

    .align  3
sau_table:
    .word   0x00000000, 0x0FFFFFE1      /* the ITCM's half */
    .word   0x20000000, 0x2FFFFFE1      /* DTCM, AXISRAM */
    .word   0x40000000, 0x4FFFFFE1      /* peripherals */
    .word   0x60000000, 0xFFFFFFE1      /* and what is above them */
    .word   0, 0, 0, 0, 0, 0, 0, 0

/*
 * An address with bit 28 set is Secure here whatever the SAU says, and a
 * case that strays to one takes this in place of the MemManage a core
 * without the Security Extension would. It is made one: the exception is
 * pended for the Non-secure state, which takes it on this one's return
 * from the frame already on its stack, and what CFSR would have said is
 * left for diff_fault() to read.
 */
    .thumb_func
SecureFault_Handler:
    ldr     r3, =0xE000ED00
    ldr     r2, [r3, #0xE4]             /* SFSR */
    str     r2, [r3, #0xE4]
    movs    r0, #0x82                   /* DACCVIOL, MMARVALID */
    tst     r2, #0x08                   /* AUVIOL */
    bne     1f
    movs    r0, #0x01                   /* IACCVIOL */
    tst     r2, #0x01                   /* INVEP: it branched there */
    beq     Secure_Fault
1:  ldr     r1, =diff_strayed
    str     r0, [r1]
    ldr     r3, =0xE002ED24             /* SHCSR_NS */
    ldr     r2, [r3]
    orr     r2, r2, #(1 << 13)          /* MEMFAULTPENDED */
    str     r2, [r3]
    dsb
    bx      lr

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

/* ---- the Non-secure half ---- */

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
    ldr     r0, =__data_lma
    ldr     r1, =__data_start
    ldr     r2, =__data_end
1:  cmp     r1, r2
    bhs     2f
    ldr     r3, [r0], #4
    str     r3, [r1], #4
    b       1b
    /* All of the RAM and not .bss alone: a read of DTCM nothing has written
     * since power-on is an ECC error, a BusFault. No stack is in use yet. */
2:  ldr     r1, =__bss_start
    ldr     r2, =__ram_end
    movs    r3, #0
3:  cmp     r1, r2
    bhs     4f
    str     r3, [r1], #4
    b       3b
4:  ldr     r0, =0xE000ED88             /* CP10 and CP11 */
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
