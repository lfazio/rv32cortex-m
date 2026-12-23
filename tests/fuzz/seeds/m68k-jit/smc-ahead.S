/*
 * Code written while its own block runs, for CFG_SMC: the next
 * instruction, one further on, a long word over two, a byte, a MOVEM over
 * eight; and a routine written between two calls of it.
 */
    lea     top, %a0
    lea     sub, %a1
    moveq   #5, %d7
    move.l  #0x52425242, %d1    /* addqw #1,%d2, twice */
    movem.l %d1, %a1@
top:
    move.w  %d1, next
next:
    nop
    move.l  %d1, further
    addq.l  #1, %d3
    addq.l  #1, %d3
further:
    addq.l  #1, %d3
    addq.l  #1, %d3
    move.b  %d7, byte + 1       /* moveq #n,%d4 */
byte:
    moveq   #9, %d4
    move.l  #0x52855285, %d5    /* addql #1,%d5: its own code */
    movem.l %d1/%d5, %a1@(4)
    jsr     %a1@
    jsr     %a1@
    eor.w   #0x0800, %d1        /* addqw #1 and addqw #5 */
    dbf     %d7, top
    stop    #0x2700
sub:
    nop
    nop
    nop
    nop
    nop
    nop
    rts
