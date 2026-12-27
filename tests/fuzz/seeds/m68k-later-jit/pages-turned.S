/* Loops in a page that is taken away and put back, one mode and the other,
 * by a 68030's instructions: run with its tables. */
    .cpu    68030
    lea     0x11900, %a0
    lea     0x12C00, %a2
    moveq   #6, %d7
1:  moveq   #5, %d6
2:  move.l  %d6, %a2@+
    add.l   %a2@(-4), %d1
    addq.l  #1, %a0@
    dbf     %d6, 2b
    pflusha
    pmove   %tc, %a0@(16)
    ptestw  #1, %a2@, #7
    pmove   %psr, %a0@(20)
    ploadr  #5, %a0@
    pflush  #1, #7, %a2@
    move.l  #0x02000000, %d0
    eor.l   %d0, %a0@(16)
    pmove   %a0@(16), %tc
    moveq   #1, %d0
    movec   %d0, %dfc
    movec   %d0, %cacr
    moves.l %d1, %a2@
    dbf     %d7, 1b
