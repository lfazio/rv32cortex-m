/* Calls that take their operands away, frames of a long displacement, lists
 * of registers, and an address by way of memory. */
    lea     0x11900, %a0
    lea     0x11A00, %a1
    move.l  %a1, %a0@(8)
    moveq   #12, %d7
    moveq   #3, %d1
1:  move.l  %d7, %sp@-
    pea     %a0@
    bsr.l   sub
    move.l  %a0@(0, %d1:w:4), %d2
    move.l  %d2, %a0@(8, %d1:l:2)
    move.l  %a1, %a0@(8)
    move.w  ([8, %a0], %d1:w:4, 6), %d3
    add.l   %d3, ([8, %a0, %d1:w:8], 10)
    movem.l %d0-%d3/%a0-%a1, %a1@(16)
    movem.w %a1@(18), %d4-%d6
    dbf     %d7, 1b
    bra.l   out
sub:
    link.l  %a6, #-40
    movem.l %d1-%d5/%a0-%a5, %sp@-
    move.l  %a6@(12), %d0
    lea     %a6@(-40), %a5
    move.l  %d0, %a5@+
    movem.l %sp@+, %d1-%d5/%a0-%a5
    unlk    %a6
    rtd     #8
out:
    cas.l   %d1, %d2, %a0@(8)
    tas     %a0@(12)
    pack    %d1, %d2, #0x3030
