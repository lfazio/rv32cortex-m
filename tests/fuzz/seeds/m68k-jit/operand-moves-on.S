/*
 * Operands written over by the loop they are in, for CFG_SMC: a sample
 * player's step, an address that advances, a displacement and an
 * immediate stored somewhere. The translator reads such an operand as the
 * loop runs instead of building the block again (m68k_code_restless).
 */
    lea     0x11B00, %a1
    moveq   #60, %d7
top:
add:    add.l   #0x00010203, %d0
load:   move.w  0x11800, %d1
disp:   move.w  %a1@(16), %d2
imm:    move.b  #7, %a1@(33)
cmp:    cmp.w   #0x1234, %d1
    add.w   %d1, %d0
    addq.w  #1, add + 4
    addq.w  #2, load + 4
    subq.w  #2, disp + 2
    addq.b  #3, imm + 3
    add.w   %d2, cmp + 2
    dbf     %d7, top
    stop    #0x2700
