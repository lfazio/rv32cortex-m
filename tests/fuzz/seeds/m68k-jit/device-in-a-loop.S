/*
 * A device's registers from the middle of a block: polled, read and
 * written back, a long word in two halves, MOVEP, a MOVEM, a CLR that
 * reads first, a bit set. How often, how wide and at which clock period
 * is what is compared.
 */
    lea     0x15000, %a3
    moveq   #20, %d7
top:
    move.b  %a3@(1), %d0
    btst    #3, %a3@
    move.w  %a3@(2), %d1
    add.w   %d1, %a3@(4)
    move.l  %d1, %a3@(8)
    move.l  %a3@(12), %d2
    movep.l %d2, %a3@(0x30)
    movep.w %a3@(0x31), %d3
    clr.w   %a3@(6)
    bset    #7, %a3@(0x40)
    movem.w %d0-%d3, %a3@(0x50)
    st      %a3@(0x61)
    add.l   %d2, %d4
    dbf     %d7, top
    stop    #0x2700
