/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rom_start.S - from an Amiga's reset to main(), with something in every
 * vector: until main() has put a handler there, an exception prints its
 * number, its status register and its pc on the serial port, and stops.
 */

        .equ    CUSTOM, 0xDFF000
        .equ    CIA_A, 0xBFE001
        .equ    CIA_B, 0xBFD000

        .section .reset, "ax"
        .long   0x00040000              /* some of the ROM would answer there */
        .long   _start

        .text
        .even
stubs:
        .rept   254
        bsr.w   trap_in
        .endr

/* The stub's return address on the stack, the frame under it. */
trap_in:
        move.l  (%sp)+, %d7             /* its stub's end */
        sub.l   #stubs - 4, %d7         /* four times the vector */
        lsr.w   #2, %d7
        lea     (%sp), %a5              /* the frame */
        move.w  #0x7FFF, CUSTOM + 0x09A
        cmp.w   #3, %d7                 /* bus and address errors have */
        bhi.s   1f                      /* four words more first       */
        addq.l  #8, %a5
1:      moveq   #0, %d0
        move.w  (%a5), %d0
        move.l  2(%a5), -(%sp)
        move.l  %d0, -(%sp)
        move.w  %d7, %d0
        move.l  %d0, -(%sp)
        jsr     unexpected
stopped:
        stop    #0x2700                 /* nothing here wakes it: the end */
        bra.s   stopped

        .global _start
_start:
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
        lea     __data_lma, %a0
        lea     __data_start, %a1
        move.l  #__data_end, %d0
2:      cmp.l   %d0, %a1
        beq.s   3f
        move.l  (%a0)+, (%a1)+
        bra.s   2b
3:      lea     __bss_start, %a1
        move.l  #__bss_end, %d0
4:      cmp.l   %d0, %a1
        beq.s   5f
        clr.l   (%a1)+
        bra.s   4b
5:      jsr     main
        bra.w   stopped

/* The RESET instruction: the ROM is at zero again after it, and the vectors
 * under it. The registers it should have cleared are the caller's to ask. */
        .global do_reset
do_reset:
        move.l  0.w, %d1
        reset
        move.l  0.w, %d0                /* what is at zero now */
        move.b  #3, CIA_A + 0x200
        move.b  #2, CIA_A
        cmp.l   0.w, %d1                /* and that is what was */
        beq.s   1f
        moveq   #0, %d0
1:      rts

/* spin(n): the same instructions wherever they are run from, by their time. */
        .global spin, spin_end
spin:
        move.l  4(%sp), %d0
1:      addq.l  #1, %d1
        move.w  %d1, %a0
        add.l   %d1, %a0
        subq.l  #1, %d0
        bne.s   1b
        rts
spin_end:

/* Handlers: each counts, says at which level it was, and clears its request. */
        .macro  handler name, more:vararg
        .global \name
\name:  movem.l %d0-%d1/%a0-%a1, -(%sp)
        jsr     \name\()_c
        movem.l (%sp)+, %d0-%d1/%a0-%a1
        rte
        .endm

        handler level1
        handler level2
        handler level3
        handler level4
        handler level5
        handler level6
        handler level7
