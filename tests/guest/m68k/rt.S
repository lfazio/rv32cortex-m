/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rt.S - the 32-bit multiply and divide GCC calls on a 68000, which has
 * them at 16 bits only.
 *
 * libgcc's would do, and Debian's cross compiler has one libgcc, built
 * for a 68020: -m68000 links it all the same, and its `bsr.l` is on a
 * 68000 a `bsr.s` to an odd address. An address error in __umodsi3 is
 * how that reads.
 *
 * Two arguments on the stack, the result in d0; d0, d1, a0 and a1 are the
 * caller's.
 */

        .text
        .even

        .global __mulsi3
__mulsi3:
        move.w  4(%sp), %d0             /* a high, b low */
        mulu.w  10(%sp), %d0
        move.w  6(%sp), %d1             /* a low, b high */
        mulu.w  8(%sp), %d1
        add.w   %d1, %d0
        swap    %d0
        clr.w   %d0
        move.w  6(%sp), %d1
        mulu.w  10(%sp), %d1
        add.l   %d1, %d0
        rts

/* d0 / d1: the quotient in d0, the remainder in d1. */
udivmod:
        movem.l %d2-%d4, -(%sp)
        move.l  %d0, %d2
        clr.w   %d0
        swap    %d0                     /* the dividend's high word */
        cmp.l   #0x10000, %d1
        bcc.s   1f
        divu.w  %d1, %d0                /* two divides, the first's */
        move.w  %d0, %d3                /* remainder over the next  */
        swap    %d3
        move.w  %d2, %d0
        divu.w  %d1, %d0
        move.w  %d0, %d3
        clr.w   %d0
        swap    %d0
        move.l  %d0, %d1
        move.l  %d3, %d0
        bra.s   4f
1:      swap    %d2                     /* sixteen steps, a bit each */
        clr.w   %d2
        moveq   #15, %d4
2:      add.l   %d2, %d2
        addx.l  %d0, %d0
        bcs.s   3f                      /* past 32 bits: it does fit */
        cmp.l   %d1, %d0
        bcs.s   5f
3:      sub.l   %d1, %d0
        addq.w  #1, %d2
5:      dbra    %d4, 2b
        move.l  %d0, %d1
        moveq   #0, %d0
        move.w  %d2, %d0
4:      movem.l (%sp)+, %d2-%d4
        rts

        .global __udivsi3, __umodsi3
__udivsi3:
        move.l  4(%sp), %d0
        move.l  8(%sp), %d1
        bra.w   udivmod
__umodsi3:
        move.l  4(%sp), %d0
        move.l  8(%sp), %d1
        bsr.w   udivmod
        move.l  %d1, %d0
        rts

/* The magnitudes; the caller puts the signs back. */
magnitudes:
        move.l  8(%sp), %d0
        bpl.s   1f
        neg.l   %d0
1:      move.l  12(%sp), %d1
        bpl.s   2f
        neg.l   %d1
2:      bra.w   udivmod

        .global __divsi3, __modsi3
__divsi3:
        bsr.s   magnitudes
        move.b  4(%sp), %d1
        eor.b   %d1, 8(%sp)             /* the arguments are ours to use */
        bpl.s   1f
        neg.l   %d0
1:      rts
__modsi3:
        bsr.s   magnitudes
        tst.b   4(%sp)                  /* the dividend's sign */
        bpl.s   1f
        neg.l   %d1
1:      move.l  %d1, %d0
        rts
