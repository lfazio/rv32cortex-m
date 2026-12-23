/*
 * A store that raises an interrupt level, at a block's start, in its
 * middle and in the first half of a long word, the mask down and then up
 * and then let down by MOVE, ANDI and RTE: with CFG_IRQ the exception
 * comes before the next instruction on both sides.
 */
    lea     0x15010, %a3
    moveq   #12, %d7
top:
    move    #0x2000, %sr
    move.b  %d7, %a3@
    addq.l  #1, %d0
    addq.l  #1, %d0
    move.l  %d7, %a3@
    addq.l  #1, %d1
    move    #0x2700, %sr
    move.w  %d7, %a3@
    addq.l  #1, %d1
    andi    #0xF8FF, %sr
    addq.l  #1, %d2
    ori     #0x0400, %sr
    move.w  %d7, %a3@
    pea     on
    move.w  #0x2000, -(%sp)
    addq.l  #1, %d2
    rte
on: addq.l  #1, %d3
    dbf     %d7, top
    stop    #0x2700
