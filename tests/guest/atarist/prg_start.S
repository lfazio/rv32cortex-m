| SPDX-License-Identifier: Apache-2.0
|
| prg_start.S - a GEMDOS program's first instructions, and the one way it
| calls the system: a list of words, copied onto the stack in front of the
| trap. The stack is the one GEMDOS gives, at the top of the memory it
| gives, which the program keeps all of.

        .section .text.start, "ax"
        .globl  _start
_start:
        jsr     main
        move.w  %d0, -(%sp)
        move.w  #0x4C, -(%sp)           | Pterm
        trap    #1
        illegal

        .text
| long trap_call(long number, const uint16_t *words, long count)
        .globl  trap_call
trap_call:
        link    %a6, #0
        movem.l %d2-%d7/%a2-%a5, -(%sp)
        move.l  16(%a6), %d0
        move.l  12(%a6), %a0
        add.l   %d0, %d0
        lea     0(%a0,%d0.l), %a1
1:      cmp.l   %a0, %a1
        beq.s   2f
        move.w  -(%a1), -(%sp)
        bra.s   1b
2:      move.l  8(%a6), %d1
        cmp.w   #1, %d1
        beq.s   gemdos
        cmp.w   #13, %d1
        beq.s   bios
        trap    #14
        bra.s   3f
gemdos: trap    #1
        bra.s   3f
bios:   trap    #13
3:      movem.l -40(%a6), %d2-%d7/%a2-%a5
        unlk    %a6
        rts

| Everything is over: nothing interrupts a STOP at level 7, and the
| emulator ends its run there. In supervisor mode.
        .globl  park
park:   stop    #0x2700
        bra.s   park
