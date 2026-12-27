/* SPDX-License-Identifier: Apache-2.0 */
/*
 * bootinfo_start.S - bootinfo.c's first instructions. It is a kernel to the
 * ROM that starts it: linked at 0x1000 and put at 0x1000 from the start of the
 * fast memory. A kernel turns its MMU on to be where it was linked; this one
 * copies what it has bytes for to the chip memory, which is at zero, and
 * looks at the rest where it is.
 */
        .cpu    68040
        .section .text.start, "ax"
        .global _start
_start:
        lea     _start(%pc), %a0
        move.l  %a0, %d2
        sub.l   #0x1000, %d2            /* what is at zero to a kernel */
        lea     0x1000, %a1
        move.l  #_filled, %d0
1:      move.l  (%a0)+, (%a1)+
        cmp.l   %a1, %d0
        bhi.s   1b
        jmp     2f.l
2:      lea     0x80000, %sp
        move.l  %d2, -(%sp)
        jsr     main

/* As a program starts an Amiga again (the ROM Kernel Manual, ColdReboot). */
        .global again
again:
        lea     0x1000000, %a0
        sub.l   -0x14(%a0), %a0
        move.l  4(%a0), %a0
        subq.l  #2, %a0
        bra.s   3f
        .balign 4
3:      reset
        jmp     (%a0)
