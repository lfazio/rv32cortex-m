/* SPDX-License-Identifier: Apache-2.0 */
/*
 * n6_part.inc - what both Secure halves on the STM32N6 set up of the part:
 * n6_start.S, whose harness runs Non-secure, and n6_tz.S, whose runs in
 * both states. Each clobbers r0, r1, r6 and r7, and the console has the
 * RCC's address in r5.
 */

    .macro  n6_tcm_gates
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
    .endm

    .macro  n6_console
    ldr     r5, =0x56028000             /* RCC */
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
    .endm
