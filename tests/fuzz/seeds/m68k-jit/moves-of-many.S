/*
 * MOVEM whose base is one of its registers, up and down, words that are
 * sign-extended, the program's own words as data, and a list that ends in
 * the device after RAM: a bus error with some of them moved.
 */
    lea     0x11C00, %a0
    moveq   #8, %d7
top:
    movem.l %d0-%d7/%a0-%a1, -(%a0)
    movem.l %a0@+, %d0-%d6/%a1
    movem.w %a0@, %d1/%d3/%a0/%a2
    lea     0x11C00, %a0
    movem.w top(%pc), %d2-%d5
    movem.l %d2-%d5, %a0@(0x40)
    dbf     %d7, top
    lea     0x15078, %a3
    movem.l %d0-%d5, %a3@
    addq.l  #1, %d0
