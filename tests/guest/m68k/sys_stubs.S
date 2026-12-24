/* SPDX-License-Identifier: Apache-2.0 */
/*
 * sys_stubs.S - sys.c's handlers and what it runs.
 *
 * A handler here writes down the frame it was given, word for word, and
 * the stack pointer it was given it at, then returns past what raised:
 * g_skip bytes further for the exceptions whose pc is the instruction
 * itself, and as it stands for those whose pc is the next. A bus or address
 * error's is neither, but how far the 68000 had fetched: after one of those
 * it is g_next, which the program sets.
 */

        .text
        .even

/* record n words of the frame, from under the four registers saved here */
        .macro  record n
        movem.l %d0-%d1/%a0-%a1, -(%sp)
        lea     16(%sp), %a0
        move.l  %a0, g_sp
        lea     g_frame, %a1
        moveq   #\n - 1, %d0
1:      move.w  (%a0)+, (%a1)+
        dbra    %d0, 1b
        move.l  g_vec_taken, g_which
        addq.l  #1, g_count
        .endm

        .global h_short                 /* groups 1 and 2: SR, pc */
h_short:
        record  3
        move.l  g_skip, %d0
        add.l   %d0, 18(%sp)
        movem.l (%sp)+, %d0-%d1/%a0-%a1
        rte

        .global h_long                  /* group 0: four words more */
h_long:
        record  7
        movem.l (%sp)+, %d0-%d1/%a0-%a1
        addq.l  #8, %sp
        move.l  g_next, 2(%sp)
        rte

/* The trace: the pc of each, in a list, and where the program was. */
        .global h_trace
h_trace:
        movem.l %d0/%a0, -(%sp)
        move.l  g_traces, %d0
        addq.l  #1, g_traces
        lsl.l   #2, %d0
        lea     g_pcs, %a0
        move.l  10(%sp), (%a0, %d0.l)
        movem.l (%sp)+, %d0/%a0
        rte

/* The console's interrupt: which it was, and off. */
        .global h_uart
h_uart:
        record  3
        move.b  0xFFFF8002.w, %d0       /* IIR: reading it answers THRE */
        move.b  %d0, g_iir
        clr.b   0xFFFF8001.w            /* IER */
        movem.l (%sp)+, %d0-%d1/%a0-%a1
        rte

/* call_user(f, usp): f in user state, and back when it does TRAP #1. */
        .global call_user, h_back
call_user:
        move.l  4(%sp), %a0
        move.l  8(%sp), %a1
        movem.l %d2-%d7/%a2-%a6, -(%sp)
        move.l  %a1, %usp
        move.l  %a0, -(%sp)
        clr.w   -(%sp)                  /* SR: user, nothing masked */
        rte
h_back:
        addq.l  #6, %sp                 /* TRAP #1's own frame */
        movem.l (%sp)+, %d2-%d7/%a2-%a6
        rts

/* Each privileged instruction in user state, one count a refusal, then
 * the one that is not on a 68000. Two lengths, so g_skip changes. */
        .global in_user
in_user:
        move.l  #4, g_skip
        move.w  #0x2700, %sr
        andi.w  #0xF8FF, %sr
        ori.w   #0x0700, %sr
        eori.w  #0x2000, %sr
        stop    #0x2000
        move.l  #2, g_skip
        reset
        rte
        move.l  %a0, %usp
        move.l  %usp, %a0
        move.w  %d0, %sr
        move.w  %sr, g_user_sr
        move.l  %sp, g_user_sp
        trap    #1

/* STOP with the mask at 4 while the console asks at 5. d0: SR after. */
        .global stop_until_irq
stop_until_irq:
        move.b  #2, 0xFFFF8001.w        /* IER: THRE */
        stop    #0x2400
        move.w  %sr, %d0
        move.w  #0x2700, %sr
        rts

/* The program the trace is of, and the pc each trace should name: that
 * of the instruction after the one traced. */
        .global traced, k_traced
traced:
        move.w  #0xA700, %sr            /* T was clear when this began */
        moveq   #2, %d0
.Lnop:  nop
.Ldbra: dbra    %d0, .Lnop
.Lbsr:  bsr.s   .Lrts
.Ltrap: trap    #2
.Loff:  move.w  #0x2700, %sr            /* and was set when this did */
.Lret:  rts
.Lrts:  rts

        .section .rodata
        .even
k_traced:
        .long   .Lnop, .Ldbra, .Lnop, .Ldbra, .Lnop, .Ldbra
        .long   .Lbsr, .Lrts, .Ltrap
        /* the trap is taken first and then its trace, so what that names
         * is where vector 34 goes; the handler and its RTE began with T
         * clear, so nothing is traced until the MOVE that ends it */
        .long   stubs + 4 * (34 - 2)
        .long   .Lret, 0
        .text

        .bss
        .even
        .global g_frame, g_sp, g_which, g_count, g_skip, g_next, g_iir, g_pcs
        .global g_user_sr, g_user_sp, g_traces
g_frame: .space 16
g_sp:   .space  4
g_which: .space 4
g_count: .space 4
g_skip: .space  4
g_next: .space  4
g_traces: .space 4
g_pcs:  .space  128
g_user_sp: .space 4
g_user_sr: .space 2
g_iir:  .space  2
