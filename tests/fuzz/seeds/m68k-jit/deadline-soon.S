/*
 * Deadlines a device brings nearer, with CFG_TIMED, in front of
 * instructions whose time their operands decide: a shift by a register, a
 * multiply, a divide, a branch taken or not.
 */
    lea     0x15020, %a3
    moveq   #63, %d7
    move.l  #0x00054321, %d1
top:
    move.b  %d7, %a3@
    lsl.l   %d7, %d2
    mulu.w  %d1, %d2
    addq.l  #1, %d3
    ror.w   %d7, %d1
    move.b  %d3, %a3@
    divu.w  #0x7FFF, %d1
    bcs.s   1f
    muls.w  %d1, %d3
1:  btst    %d7, %d1
    beq.s   2f
    addq.l  #1, %d4
2:  dbf     %d7, top
    stop    #0x2700
