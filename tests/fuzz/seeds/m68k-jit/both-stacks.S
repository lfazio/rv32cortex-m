/*
 * The user's stack pointer moved by the supervisor, then the user's own
 * program, which comes back by a TRAP, in a loop; and at the end the user
 * at memory that answers the supervisor alone, which one block reads for
 * the one and has refused to the other.
 */
    lea     0x15100, %a5
    moveq   #6, %d7
    lea     0x12800, %a0
    move.l  %a0, %usp
    move.l  %a5@, %d0
    move    #0x0000, %sr
top:
    pea     %a0@(4)
    move.l  (%sp)+, %d1
    trap    #3
    link    %a6, #-8
    move.l  %d1, %a6@(-4)
    unlk    %a6
    chk     #0x7FFF, %d1
    trapv
    dbf     %d7, top
    move.l  %a5@, %d2
