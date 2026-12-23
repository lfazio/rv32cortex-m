/*
 * Sums and differences of more than a register, in both directions and
 * decimal: X from one to the next, and Z that only ever goes away.
 */
    lea     0x11920, %a0
    lea     0x11B20, %a1
    moveq   #30, %d7
top:
    moveq   #0, %d0
    add.l   %d0, %d0            /* X clear, Z set */
    addx.l  -(%a0), -(%a1)
    addx.l  -(%a0), -(%a1)
    addx.w  %d1, %d2
    negx.l  %d3
    subx.l  %d2, %d4
    subx.b  -(%a0), -(%a1)
    subx.b  -(%a0), -(%a1)
    sne     %d5
    abcd    -(%a0), -(%a1)
    abcd    -(%a0), -(%a1)
    sbcd    %d1, %d2
    nbcd    %d3
    roxl.l  #1, %d4
    roxr.w  %d7, %d1
    move    %sr, %d6
    eor.w   %d6, %d5
    adda.w  #16, %a0
    adda.w  #14, %a1
    dbf     %d7, top
    stop    #0x2700
