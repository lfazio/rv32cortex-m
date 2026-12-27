/* Bit fields of a register and of memory, long multiplies and divides, and
 * what a 68020 looks at the status register for. */
    lea     0x11900, %a0
    move.l  #0x12345678, %d1
    moveq   #20, %d7
1:  bfextu  %d1{#5:#11}, %d2
    bfexts  %a0@(4){%d7:#9}, %d3
    bfins   %d2, %a0@{%d7:%d3}
    bfffo   %a0@{#3:#17}, %d4
    bfset   %d1{%d4:#3}
    bfclr   %a0@(3){#1:#7}
    bfchg   %a0@(1){%d2:#1}
    bftst   %d1{#30:#8}
    mulu.l  %d1, %d5
    mulsl   %d1, %d6:%d2
    divsl.l %d7, %d3:%d2
    divul.l %d7, %d3:%d5
    divu.w  %d7, %d6
    extb.l  %d6
    chk.l   %d1, %d2
    trapvs
    move.w  %d7, %ccr
    move.w  %ccr, %d0
    eori.b  #21, %ccr
    addx.l  %d0, %d1
    dbf     %d7, 1b
