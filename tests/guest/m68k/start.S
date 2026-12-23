/* SPDX-License-Identifier: Apache-2.0 */
/*
 * start.S - a 68000 guest's start-up, and a handler for all 256 vectors.
 *
 * Every vector has a stub of its own, a `bsr` whose return address is
 * therefore the vector's number. A guest that wants one puts its handler
 * in g_vec[] -- the table itself is in ROM and a 68000 has no base
 * register to move it -- and is entered with the exception's frame on
 * top of the stack, as if the vector had named it. Any other prints its
 * number, the frame's status register, pc and, for a bus or address
 * error, the address, and exits 99: an exception nobody expected says
 * which it was, instead of running whatever the vector held.
 */

        .equ    UART, 0xFFFF8000        /* 0xFF8000, as (xxx).W */
        .equ    LSR, 5
        .equ    STACK, 1024             /* what a guest is sure of */

        .section .vectors, "a"
        /* Zero: the loader's stack, the top of what RAM there is. */
        .long   0
        .long   _start
        .set    i, 2
        .rept   254
        .long   stubs + 4 * (i - 2)
        .set    i, i + 1
        .endr

        .text
        .even
        .global stubs
stubs:
        .rept   254
        bsr.w   trap_in
        .endr

/* The stub's return address on the stack, the frame under it. */
trap_in:
        movem.l %d0/%a0, -(%sp)
        move.l  8(%sp), %d0             /* its stub's end */
        sub.l   #stubs - 4, %d0         /* four times the vector */
        lea     g_vec, %a0
        move.l  (%a0, %d0.l), 8(%sp)    /* where rts will go */
        beq.s   unhandled
        lsr.w   #2, %d0
        move.l  %d0, g_vec_taken
        movem.l (%sp)+, %d0/%a0
        rts

unhandled:
        move.l  %d0, %d7
        lsr.w   #2, %d7                 /* the vector */
        lea     12(%sp), %a5            /* the frame */
        lea     m_trap(%pc), %a0
        bsr.w   puts
        move.l  %d7, %d1
        moveq   #2, %d2
        bsr.w   phex
        cmp.w   #3, %d7                 /* bus and address errors have */
        bhi.s   1f                      /* four words more first       */
        lea     m_at(%pc), %a0
        bsr.w   puts
        move.l  2(%a5), %d1
        moveq   #8, %d2
        bsr.w   phex
        addq.l  #8, %a5
1:      lea     m_sr(%pc), %a0
        bsr.w   puts
        moveq   #0, %d1
        move.w  (%a5), %d1
        moveq   #4, %d2
        bsr.w   phex
        lea     m_pc(%pc), %a0
        bsr.w   puts
        move.l  2(%a5), %d1
        moveq   #8, %d2
        bsr.w   phex
        moveq   #10, %d0
        bsr.w   putc
        moveq   #99, %d1
        bra.w   leave

m_trap: .asciz  "UNEXPECTED TRAP vector "
m_at:   .asciz  " at "
m_sr:   .asciz  " sr "
m_pc:   .asciz  " pc "
m_ram:  .asciz  "guest: does not fit the RAM it was given\n"
        .even

        .global _start
_start:
        /* The loader's stack is the end of RAM: is there room under it? */
        lea     __bss_end + STACK, %a0
        cmp.l   %a0, %sp
        bcc.s   1f
        lea     m_ram(%pc), %a0
        bsr.w   puts
        move.l  #224, %d1
        bra.w   leave

1:      lea     __data_lma, %a0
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
        move.l  %d0, %d1
/* Exit with d1: newlib's number, answered by the platform. */
leave:
        moveq   #93, %d0
        trap    #0
        stop    #0x2700
        bra.s   leave

/* putc(d0), puts(a0), phex(the low d2 digits of d1): d0, d1, d2, a0. */
putc:
        btst    #5, (UART + LSR).w      /* THR empty */
        beq.s   putc
        move.b  %d0, (UART).w
        rts
puts:
        move.b  (%a0)+, %d0
        beq.s   1f
        bsr.s   putc
        bra.s   puts
1:      rts
phex:
        moveq   #8, %d0
        sub.l   %d2, %d0
        lsl.l   #2, %d0
        lsl.l   %d0, %d1                /* the first digit on top */
1:      rol.l   #4, %d1
        moveq   #15, %d0
        and.l   %d1, %d0
        move.b  digits(%pc, %d0.w), %d0
        bsr.s   putc
        subq.l  #1, %d2
        bne.s   1b
        rts
digits: .ascii  "0123456789abcdef"

        .bss
        .even
        .global g_vec, g_vec_taken
g_vec:  .space  1024
g_vec_taken:
        .space  4
