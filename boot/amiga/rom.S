/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rom.S - from an Amiga 4000's reset to main() of loadlinux.c, and from there
 * into the kernel.
 *
 * Every vector has something in it: an exception that nobody expected says
 * its number, its status register and its pc on the serial port, and stops.
 */

        .cpu    68040

        .equ    CUSTOM, 0xDFF000
        .equ    CIA_A, 0xBFE001

        .section .reset, "ax"
        .long   __stack_top             /* what the processor starts with */
        .long   _start

        .text
        .even
stubs:
        .rept   254
        bsr.w   trap_in
        .endr

/* The stub's return address on the stack, the frame under it. */
trap_in:
        move.l  (%sp)+, %d7
        sub.l   #stubs - 4, %d7         /* four times the vector */
        lsr.w   #2, %d7
        move.l  2(%sp), %d6
        moveq   #0, %d5
        move.w  (%sp), %d5
        movem.l %d5-%d6, -(%sp)
        move.l  %d7, -(%sp)
        jsr     unexpected
        .global park
park:
1:      stop    #0x2700                 /* nothing wakes it: the end */
        bra.s   1b

/*
 * How a program starts an Amiga again (the ROM Kernel Manual's ColdReboot):
 * RESET, which puts the ROM at zero, and a jump to the RESET in front of
 * where the ROM starts, both in the one long word that has been fetched.
 */
        .balign 4
        nop
        reset
        .global _start
_start:
        move.w  #0x2700, %sr
        lea     __stack_top, %sp
        move.b  #3, CIA_A + 0x200       /* the ROM away from zero */
        move.b  #2, CIA_A
        move.w  #0x7FFF, CUSTOM + 0x09A
        move.w  #0x7FFF, CUSTOM + 0x096
        move.w  #0x7FFF, CUSTOM + 0x09C
        lea     stubs, %a0
        lea     8, %a1
        move.w  #253, %d0
1:      move.l  %a0, (%a1)+
        addq.l  #4, %a0
        dbra    %d0, 1b
        lea     __bss_start, %a1
        move.l  #__bss_end, %d0
2:      cmp.l   %d0, %a1
        beq.s   3f
        clr.l   (%a1)+
        bra.s   2b
3:      jsr     main
        bra.w   park

/*
 * enter(entry): the caches with nothing in them, and off; and the MMU's
 * translation, which nobody has turned on.
 */
        .global enter
enter:
        move.l  4(%sp), %a0
        moveq   #0, %d0
        cpusha  %bc
        movec   %d0, %cacr
        movec   %d0, %tc
        jmp     (%a0)
