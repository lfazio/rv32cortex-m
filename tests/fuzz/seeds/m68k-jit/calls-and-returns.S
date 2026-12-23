/*
 * JSR, BSR and RTS from several places, a JMP through a table and a
 * return to an address that was pushed: a computed exit looks its target
 * up (emu_jit_ibtc), and the wrong one is another good address.
 */
    moveq   #40, %d7
top:
    bsr.s   one
    jsr     two
    lea     one, %a0
    jsr     %a0@
    moveq   #3, %d0
    and.w   %d7, %d0
    add.w   %d0, %d0
    move.w  table(%pc, %d0.w), %d0
    jmp     table(%pc, %d0.w)
table:
    .word   c0 - table, c1 - table, c2 - table, c3 - table
c0: addq.l  #1, %d1
    bra.s   on
c1: pea     on
    rts
c2: bsr.s   two
    bra.s   on
c3: sub.l   %d7, %d1
on: dbf     %d7, top
    stop    #0x2700
one:
    addq.l  #3, %d2
    rts
two:
    add.l   %d1, %d2
    bsr.s   one
    rts
