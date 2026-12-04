/* SPDX-License-Identifier: Apache-2.0 */
/*
 * sdtrig-action.S - which actions mcontrol keeps.
 *
 * probe-march: rv32ima_zicsr
 * probe-models: spike
 * probe-spike-isa: rv32ima_zicsr
 * probe-regs: s2 s3 s4 s5 s6 s7 s8 s9
 *
 *   scripts/run-probe.py tests/arch-test/probes/sdtrig-action.S
 *
 * action is WARL (debug specification 1.0, table 5.4): 0 a breakpoint
 * exception, 1 entering debug mode -- legal only with dmode, which a hart
 * with no debug module keeps 0 -- and 2, 3 and 4 the trace actions,
 * trace-on, trace-off and trace-notify (the Trace Control Interface 1.0,
 * 6.2.1: "the debugger should read back the mcontrol CSR after setting
 * the desired trace action to verify that the option exists"). The
 * emulator keeps 0, 2, 3 and 4 and reads anything else back as 0; so
 * does Spike (legalize_action), which is the reference -- Sail has no
 * Sdtrig. Each case writes mcontrol for M, load, with one action, and
 * keeps the action read back:
 *
 *   s2  action 1             0
 *   s3  action 2             2
 *   s4  action 3             3
 *   s5  action 4             4
 *   s6  action 5             0
 *   s7  action 15            0
 *   s8  the whole of tdata1 after action 4, as written: 0x20004041
 *   s9  the last case reached
 *
 * No trigger fires: the matching address is never loaded. Spike does not
 * model what a trace action does when it fires, and aborts; what the
 * emulator does is tests/guest/etrace.c's, held to the E-Trace
 * reference flow (tests/trace/etrace_check.py).
 *
 * Spike (f8a060b) gives all eight; so does the emulator on both backends.
 */
    .option norvc
    .section .text.init
    .globl rvtest_entry_point
rvtest_entry_point:
    la   t0, mtrap
    csrw mtvec, t0
    li   s9, 0
    csrw tselect, zero
    la   t0, word
    csrw tdata2, t0
    li   t2, 0x20000041         # mcontrol: m, load

    li   t1, 1 << 12
    or   t0, t2, t1
    csrw tdata1, t0
    csrr t0, tdata1
    srli t0, t0, 12
    andi s2, t0, 15
    li   s9, 1

    li   t1, 2 << 12
    or   t0, t2, t1
    csrw tdata1, t0
    csrr t0, tdata1
    srli t0, t0, 12
    andi s3, t0, 15
    li   s9, 2

    li   t1, 3 << 12
    or   t0, t2, t1
    csrw tdata1, t0
    csrr t0, tdata1
    srli t0, t0, 12
    andi s4, t0, 15
    li   s9, 3

    li   t1, 5 << 12
    or   t0, t2, t1
    csrw tdata1, t0
    csrr t0, tdata1
    srli t0, t0, 12
    andi s6, t0, 15
    li   s9, 4

    li   t1, 15 << 12
    or   t0, t2, t1
    csrw tdata1, t0
    csrr t0, tdata1
    srli t0, t0, 12
    andi s7, t0, 15
    li   s9, 5

    li   t1, 4 << 12
    or   t0, t2, t1
    csrw tdata1, t0
    csrr s8, tdata1
    srli t0, s8, 12
    andi s5, t0, 15
    li   s9, 6

    csrw tdata1, zero
    la   t0, tohost
    li   t1, 1
    sw   t1, 0(t0)
2:  j    2b

    .align 2
mtrap:
    csrr s9, mcause
    ori  s9, s9, 0x100
    la   t0, tohost
    li   t1, 1
    sw   t1, 0(t0)
3:  j    3b

    .data
    .align 4
word:   .word 0x12345678
    .align 6
    .globl tohost
tohost: .quad 0
    .globl fromhost
fromhost: .quad 0
