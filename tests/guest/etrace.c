/* SPDX-License-Identifier: Apache-2.0 */
/*
 * etrace.c - E-Trace from the guest's side (docs/trace.md).
 *
 * Programs the Trace Control Interface as a debugger would: the RAM
 * sink first (activate, point it at a buffer in this guest's RAM,
 * enable), then the encoder (activate, enable, start tracing). Runs
 * something with every kind of discontinuity the encoder reports --
 * branches both ways, calls and returns through registers, ecalls and
 * an illegal instruction taken and returned from by mret, a software
 * interrupt in the middle of a loop, and a stretch of U-mode entered by
 * mret and left by an ecall (two privilege changes) -- stops tracing,
 * disables the sink so it flushes, and prints what the sink wrote
 * between ETRACE-BEGIN and ETRACE-END, as hex.
 *
 * Under the JIT a block built while tracing reports its control
 * transfers and the encoder walks the image between them (stage 2), so
 * the events that end a walk are made where translated code runs, in
 * loops hot enough to be translated: tracing started by a store in a
 * loop and stopped by an AMO in one, then a second session started by an
 * AMO and stopped by a store; a load that faults in the middle of a
 * block, and a software interrupt raised by a block's store (work2); and
 * code translated before tracing starts, then traced (spin).
 *
 * Then Sdtrig's trace actions (trig_*): six sessions started and stopped
 * by triggers -- on an instruction, a store and a load -- with
 * notifications in and out of a jalr's target, a trace-off followed at
 * once by a trace-on (tracing goes on), both on one instruction (that
 * one traced alone), a trace-off followed by an exception and by an
 * interrupt, and one at a loop's label reached the second time; and four
 * triggers that must start nothing: a trace-on with trTeInstTrigEnable
 * clear, a trace-off and a notification with tracing off, and a trace-on on
 * a load that faults; and the trigger
 * that stopped one disarmed by the next instruction. With mstatus.MIE
 * clear but for the interrupt, which a breakpoint trigger would not fire
 * through and a trace action must. The line before the sink names, for
 * each of these sessions, where it must start and end and how many
 * notifications it must report.
 *
 * tests/trace/etrace_check.py reads that: the reference encoder must
 * have written the same packets from the hart's rows, and the reference
 * decoder must turn these packets back into the instructions the hart
 * retired; under the JIT, the rows and packets must be those of the
 * interpreter feeding the encoder (EMU_ETRACE_STAND_ASIDE).
 */

#include <stdint.h>

#define UART (*(volatile uint8_t *)0x10000000u)
#define TE(off) (*(volatile uint32_t *)(0x0D000000u + (off)))
#define RAM(off) (*(volatile uint32_t *)(0x0D010000u + (off)))

#define TE_ACTIVE 1u
#define TE_ENABLE 2u
#define TE_INST_TRACING 4u
#define TE_TRIG_ENABLE (1u << 11) /* trTeInstTrigEnable */
#define RAM_ACTIVE 1u
#define RAM_ENABLE 2u

#ifndef ETRACE_N
#define ETRACE_N 300
#endif

#define MSIP (*(volatile uint32_t *)0x02000000u)
/* Nothing answers: a load access fault. Its bits 18, 19 and 31 set, for the
 * longest packet there is: 77 bits, its last this address's. */
#define NOWHERE 0x8F0C0000u

static uint32_t g_buf[4096]; /* 16 KB of trace */
volatile uint32_t g_traps;
volatile uint32_t g_irqs;
volatile uint32_t g_resume; /* where U-mode's ecall returns to, in M */

static void pc_(char c)
{
    UART = (uint8_t)c;
}

static void ps_(const char *s)
{
    while (*s != '\0') {
        pc_(*s++);
    }
}

static void phex(uint32_t v, int digits)
{
    for (int i = 4 * (digits - 1); i >= 0; i -= 4) {
        pc_("0123456789abcdef"[(v >> i) & 0xFu]);
    }
}

/*
 * Every trap here is one this file raised. The software interrupt:
 * counted, MSIP cleared and MSIE with it. An ecall from U-mode: back to M at
 * g_resume. Anything else (ecall from M, the illegal CSR access, work2's
 * load, all 4 bytes): counted, and returned past.
 */
__attribute__((naked, aligned(4))) void etrace_trap(void)
{
    __asm__ volatile("addi sp, sp, -16\n\t"
                     "sw   t0, 0(sp)\n\t"
                     "sw   t1, 4(sp)\n\t"
                     "csrr t0, mcause\n\t"
                     "bltz t0, 1f\n\t"
                     "li   t1, 8\n\t"
                     "beq  t0, t1, 2f\n\t"
                     "csrr t0, mepc\n\t"
                     "addi t0, t0, 4\n\t"
                     "csrw mepc, t0\n\t"
                     "la   t0, g_traps\n\t"
                     "j    3f\n"
                     "1:\n\t"
                     "li   t0, 0x02000000\n\t"
                     "sw   zero, 0(t0)\n\t"
                     "li   t0, 0x8\n\t"
                     "csrc mie, t0\n\t"
                     "la   t0, g_irqs\n\t"
                     "j    3f\n"
                     "2:\n\t"
                     "la   t0, g_resume\n\t"
                     "lw   t0, 0(t0)\n\t"
                     "csrw mepc, t0\n\t"
                     "li   t0, 0x1800\n\t"
                     "csrs mstatus, t0\n\t" /* MPP = M */
                     "la   t0, g_traps\n"
                     "3:\n\t"
                     "lw   t1, 0(t0)\n\t"
                     "addi t1, t1, 1\n\t"
                     "sw   t1, 0(t0)\n\t"
                     "lw   t1, 4(sp)\n\t"
                     "lw   t0, 0(sp)\n\t"
                     "addi sp, sp, 16\n\t"
                     "mret\n\t");
}

/* A stretch of U-mode: a loop with a branch both ways, then an ecall. */
__attribute__((naked, aligned(4))) void etrace_user(void)
{
    __asm__ volatile("li   t0, 200\n"
                     "1:\n\t"
                     "addi t0, t0, -1\n\t"
                     "andi t1, t0, 3\n\t"
                     "beqz t1, 2f\n\t"
                     "addi t2, t2, 1\n"
                     "2:\n\t"
                     "bnez t0, 1b\n\t"
                     "li   a7, 0x7777\n\t"
                     "ecall\n");
}

#ifndef RV32_EXT_PMP
#define RV32_EXT_PMP 1
#endif

/* mret into etrace_user, and back here when its ecall traps. U-mode
 * needs a PMP entry: with none, it can reach nothing. A build without the
 * unit is another matter: everything is reached, and these two CSRs would
 * be two traps that g_traps did not mean to count. */
static void to_user(void)
{
    __asm__ volatile(
#if RV32_EXT_PMP
                     "li    t0, -1\n\t"
                     "csrw  pmpaddr0, t0\n\t"
                     "li    t0, 0x0F\n\t" /* TOR, RWX */
                     "csrw  pmpcfg0, t0\n\t"
#endif
                     "la    t0, 1f\n\t"
                     "la    t1, g_resume\n\t"
                     "sw    t0, 0(t1)\n\t"
                     "li    t0, 0x1800\n\t"
                     "csrc  mstatus, t0\n\t" /* MPP = U */
                     "la    t0, etrace_user\n\t"
                     "csrw  mepc, t0\n\t"
                     /* branches in the map at the mret: a privilege
                      * change with branches to report (ppccd_br) */
                     "li    t2, 3\n"
                     "2:\n\t"
                     "addi  t2, t2, -1\n\t"
                     "bnez  t2, 2b\n\t"
                     "mret\n"
                     "1:\n\t"
                     :
                     :
                     : "t0", "t1", "t2", "a7", "memory");
}

/*
 * A machine software interrupt, enabled now and raised in the middle of
 * work(): taken at the next instruction, on the host as on a board. (The
 * timer is not: the host's mtime moves between run slices, and the whole
 * trace fits in one.)
 */
static void arm_soft(void)
{
    __asm__ volatile("csrs mie, %0\n\tcsrs mstatus, %1" : : "r"(0x8u), "r"(0x8u));
}

__attribute__((noinline)) static int f_add(int a, int b)
{
    return a + b;
}

__attribute__((noinline)) static int f_mix(int a, int b)
{
    return (a ^ (b << 3)) - b;
}

typedef int (*op_t)(int, int);
static volatile op_t g_ops[2] = {f_add, f_mix};

__attribute__((noinline)) static int work(int n)
{
    int acc = 7;

    for (int i = 0; i < n; i++) {
        if (i == n / 2) {
            MSIP = 1u; /* the interrupt, in the middle of the loop */
        }
        if ((i % 3) == 0) {
            acc = g_ops[i & 1](acc, i); /* a call through a register */
        } else if (acc > 1000) {
            acc -= 999;
        } else {
            acc += i;
        }
    }
    return acc;
}

/*
 * Stage 2's events, in a loop hot enough to be translated. A load at
 * NOWHERE on one iteration, in the middle of its block: the encoder
 * walks to the fault. And a software interrupt raised by a store the
 * block makes, followed by a CSR read the translator declines, so the
 * block ends there and the interrupt is taken where the interpreter
 * takes it, at the next instruction -- the store and the read in one asm,
 * so the compiler puts nothing between them.
 */
__attribute__((noinline)) static int work2(int n)
{
    int acc = 0;

    for (int i = 0; i < n; i++) {
        const uint32_t at = (i == n / 3) ? NOWHERE : (uint32_t)&g_traps;
        uint32_t v = 0u;

        __asm__ volatile(".option push\n\t.option norvc\n\t"
                         "lw %0, 0(%1)\n\t.option pop"
                         : "+r"(v)
                         : "r"(at)
                         : "memory");
        __asm__ volatile("sw %0, 0(%1)\n\tcsrr zero, mscratch"
                         :
                         : "r"((i == (2 * n) / 3) ? 1u : 0u), "r"(&MSIP)
                         : "memory");
        acc += (int)v + i;
    }
    return acc;
}

/*
 * Sdtrig's trace actions. mcontrol for M, on an instruction, a store or a
 * load, and its action: 2 trace-on, 3 trace-off, 4 trace-notify.
 */
#define MC_EXEC 0x20000044u
#define MC_STORE 0x20000042u
#define MC_LOAD 0x20000041u
#define ACT_ON (2u << 12)
#define ACT_OFF (3u << 12)
#define ACT_NOTIFY (4u << 12)

static void trig_set(uint32_t slot, uint32_t tdata1, uint32_t addr)
{
    __asm__ volatile("csrw tselect, %0\n\t"
                     "csrw tdata1, zero\n\t"
                     "csrw tdata2, %2\n\t"
                     "csrw tdata1, %1"
                     :
                     : "r"(slot), "r"(tdata1), "r"(addr)
                     : "memory");
}

static void trig_clear(void)
{
    trig_set(1u, 0u, 0u);
    trig_set(0u, 0u, 0u);
}

/* The words the store and load triggers watch, touched nowhere else. */
volatile uint32_t g_von, g_voff, g_never;

/*
 * The instructions the triggers fire on, by label. Each function is
 * called with its triggers armed, and rearms them as it goes: mcontrol
 * has two (RV_TRIG_COUNT).
 */
extern char trig_b[], trig_c_on[], trig_c_ntf[], trig_c_off[];
extern char trig_d_on[], trig_d_off1[], trig_d_on2[], trig_d_off[];
extern char trig_f_one[], trig_h_on[], trig_h_off[], trig_i_on[], trig_i_off[];
extern char trig_j_on[], trig_j_loop[];
void trig_bf(void);
void f_ntf(void);
void trig_c(void (*f)(void));
void trig_d(volatile uint32_t *on, volatile uint32_t *off);
void trig_f(void);
void trig_h(void);
void trig_i(volatile uint32_t *msip);
void trig_j(void);

__asm__(".text\n\t.option push\n\t.option norvc\n\t"
        /* trig_b: one instruction a trigger will not start tracing at */
        ".globl trig_bf\n\t.align 2\n"
        "trig_bf:\n\t.globl trig_b\n"
        "trig_b:\n\taddi t1, t1, 1\n\tret\n\t"
        /* f_ntf: a notification after a jalr, which reports it anyway */
        ".globl f_ntf\n\t.align 2\n"
        "f_ntf:\n\taddi a2, a2, 1\n\tret\n\t"
        /* trig_c: on; notifications, in line and at a jalr's target; off */
        ".globl trig_c\n\t.align 2\n"
        "trig_c:\n\t"
        "mv   a1, ra\n\t"
        "li   t0, 5\n\t"
        ".globl trig_c_on\n"
        "trig_c_on:\n\t"
        "addi t1, zero, 0\n\t" /* trace-on: the first traced */
        "csrw tselect, zero\n\t"
        "csrw tdata1, zero\n\t"
        "la   t2, trig_c_ntf\n\t"
        "csrw tdata2, t2\n\t"
        "li   t2, 0x20004044\n\t"
        "csrw tdata1, t2\n\t"
        "li   t2, 1\n\t"
        "csrw tselect, t2\n\t"
        "csrw tdata1, zero\n\t"
        "csrw tdata2, a0\n\t"
        "li   t2, 0x20004044\n\t"
        "csrw tdata1, t2\n"
        "1:\n\t"
        "addi t0, t0, -1\n\t"
        ".globl trig_c_ntf\n"
        "trig_c_ntf:\n\t"
        "addi t1, t1, 1\n\t" /* notify, reached in line: reported for it */
        "jalr ra, 0(a0)\n\t"
        "bnez t0, 1b\n\t"
        "li   t2, 1\n\t"
        "csrw tselect, t2\n\t"
        "csrw tdata1, zero\n\t"
        "la   t2, trig_c_off\n\t"
        "csrw tdata2, t2\n\t"
        "li   t2, 0x20003044\n\t"
        "csrw tdata1, t2\n\t"
        ".globl trig_c_off\n"
        "trig_c_off:\n\t"
        "addi t1, t1, 2\n\t" /* trace-off: the last traced */
        "addi t1, t1, 3\n\t"
        "mv   ra, a1\n\t"
        "ret\n\t"
        /* trig_d: on by a store, off and on at once, off by a load */
        ".globl trig_d\n\t.align 2\n"
        "trig_d:\n\t"
        ".globl trig_d_on\n"
        "trig_d_on:\n\t"
        "sw   zero, 0(a0)\n\t" /* trace-on, a store trigger */
        "csrw tselect, zero\n\t"
        "csrw tdata1, zero\n\t"
        "la   t2, trig_d_off1\n\t"
        "csrw tdata2, t2\n\t"
        "li   t2, 0x20003044\n\t"
        "csrw tdata1, t2\n\t"
        "li   t2, 1\n\t"
        "csrw tselect, t2\n\t"
        "csrw tdata1, zero\n\t"
        "la   t2, trig_d_on2\n\t"
        "csrw tdata2, t2\n\t"
        "li   t2, 0x20002044\n\t"
        "csrw tdata1, t2\n\t"
        ".globl trig_d_off1\n"
        "trig_d_off1:\n\t"
        "addi t1, t1, 1\n\t" /* trace-off ... */
        ".globl trig_d_on2\n"
        "trig_d_on2:\n\t"
        "addi t1, t1, 2\n\t" /* ... and trace-on next: it stays on */
        "li   t2, 1\n\t"
        "csrw tselect, t2\n\t"
        "csrw tdata1, zero\n\t"
        "csrw tselect, zero\n\t"
        "csrw tdata1, zero\n\t"
        "csrw tdata2, a1\n\t"
        "li   t2, 0x20003041\n\t"
        "csrw tdata1, t2\n\t"
        "addi t1, t1, 3\n\t"
        ".globl trig_d_off\n"
        "trig_d_off:\n\t"
        "lw   t0, 0(a1)\n\t" /* trace-off, a load trigger: the last */
        "csrw tdata1, zero\n\t" /* disarmed, with the stop held for it */
        "ret\n\t"
        /* trig_f: on and off on one instruction */
        ".globl trig_f\n\t.align 2\n"
        "trig_f:\n\t"
        "addi t1, t1, 1\n\t"
        ".globl trig_f_one\n"
        "trig_f_one:\n\t"
        "addi t1, t1, 2\n\t" /* traced alone */
        "addi t1, t1, 3\n\t"
        "ret\n\t"
        /* trig_h: off and notify, then an exception, which is not traced */
        ".globl trig_h\n\t.align 2\n"
        "trig_h:\n\t"
        ".globl trig_h_on\n"
        "trig_h_on:\n\t"
        "addi t1, t1, 1\n\t"
        "csrw tselect, zero\n\t"
        "csrw tdata1, zero\n\t"
        "la   t2, trig_h_off\n\t"
        "csrw tdata2, t2\n\t"
        "li   t2, 0x20004044\n\t"
        "csrw tdata1, t2\n\t"
        "li   a7, 0x7777\n\t" /* no semihosting call */
        ".globl trig_h_off\n"
        "trig_h_off:\n\t"
        "addi t1, t1, 2\n\t" /* the last, its notification the end's report */
        "ecall\n\t"
        "addi t1, t1, 3\n\t"
        "ret\n\t"
        /*
         * trig_j: off at a loop's label the second time, reached by a jalr
         * after once in line -- E-Trace 2.1 7.5.1's case: the end's report
         * is the jalr's, and only ended_ntr tells the decoder it is not the
         * first time
         */
        ".globl trig_j\n\t.align 2\n"
        "trig_j:\n\t"
        ".globl trig_j_on\n"
        "trig_j_on:\n\t"
        "addi t1, t1, 1\n\t"
        "la   t2, trig_j_loop\n\t"
        "li   t0, 0\n\t"
        ".globl trig_j_loop\n"
        "trig_j_loop:\n\t"
        "addi t1, t1, 2\n\t"
        "bnez t0, 2f\n\t"
        "li   t0, 1\n\t"
        "li   a3, 1\n\t"
        "csrw tselect, a3\n\t"
        "csrw tdata1, zero\n\t"
        "csrw tdata2, t2\n\t"
        "li   a3, 0x20003044\n\t"
        "csrw tdata1, a3\n\t"
        "jalr zero, 0(t2)\n"
        "2:\n\t"
        "ret\n\t"
        /* trig_i: off on the store that raises an interrupt, taken next */
        ".globl trig_i\n\t.align 2\n"
        "trig_i:\n\t"
        ".globl trig_i_on\n"
        "trig_i_on:\n\t"
        "addi t1, t1, 1\n\t"
        "li   t2, 1\n\t"
        ".globl trig_i_off\n"
        "trig_i_off:\n\t"
        "sw   t2, 0(a0)\n\t"
        "addi t1, t1, 3\n\t"
        "ret\n\t"
        ".option pop\n");

/* A load the trigger watches, from nowhere: it faults, never retires. */
static void load_nowhere(void)
{
    uint32_t v = 0u;

    __asm__ volatile(".option push\n\t.option norvc\n\t"
                     "lw %0, 0(%1)\n\t.option pop"
                     : "+r"(v)
                     : "r"(NOWHERE)
                     : "memory");
}

static void ps_trig(int session, const char *first, const char *last, uint32_t notify)
{
    ps_(" s");
    pc_((char)('0' + session));
    pc_('=');
    phex((uint32_t)first, 8);
    pc_(',');
    phex((uint32_t)last, 8);
    pc_(',');
    pc_((char)('0' + notify));
}

/* What mcontrol keeps of each action written: a nibble each. */
static uint32_t trig_actions(void)
{
    static const uint8_t acts[6] = {1u, 2u, 3u, 4u, 5u, 15u};
    uint32_t got = 0u;

    for (int i = 0; i < 6; i++) {
        uint32_t d;

        trig_set(0u, MC_LOAD | ((uint32_t)acts[i] << 12), (uint32_t)&g_never);
        __asm__ volatile("csrr %0, tdata1" : "=r"(d));
        got = (got << 4) | ((d >> 12) & 15u);
    }
    trig_clear();
    return got;
}

/*
 * Sessions 3 to 8, all started and stopped by triggers, tracing off
 * between; the encoder enabled throughout, so only a trigger can start
 * one.
 */
static void trig_sessions(void)
{
    __asm__ volatile("csrc mstatus, %0" : : "r"(0x8u)); /* MIE 0 */

    /* trTeInstTrigEnable clear: a trace-on does nothing. */
    TE(0x000) = TE_ACTIVE | TE_ENABLE;
    trig_set(0u, MC_EXEC | ACT_ON, (uint32_t)trig_b);
    trig_bf();
    trig_clear();
    TE(0x000) = TE_ACTIVE | TE_ENABLE | TE_TRIG_ENABLE;

    /* Set, and nothing traced: a trace-off or a notification does nothing. */
    trig_set(0u, MC_EXEC | ACT_OFF, (uint32_t)trig_b);
    trig_bf();
    trig_set(0u, MC_EXEC | ACT_NOTIFY, (uint32_t)trig_b);
    trig_bf();
    trig_clear();

    /* A trace-on on a load that faults: it did not retire. */
    trig_set(0u, MC_LOAD | ACT_ON, NOWHERE);
    load_nowhere();
    trig_clear();

    trig_set(0u, MC_EXEC | ACT_ON, (uint32_t)trig_c_on);
    trig_c(f_ntf);
    trig_clear();

    trig_set(0u, MC_STORE | ACT_ON, (uint32_t)&g_von);
    trig_d(&g_von, &g_voff);
    trig_clear();

    trig_set(0u, MC_EXEC | ACT_ON, (uint32_t)trig_f_one);
    trig_set(1u, MC_EXEC | ACT_OFF, (uint32_t)trig_f_one);
    trig_f();
    trig_clear();

    trig_set(0u, MC_EXEC | ACT_ON, (uint32_t)trig_h_on);
    trig_set(1u, MC_EXEC | ACT_OFF, (uint32_t)trig_h_off);
    trig_h();
    trig_clear();

    trig_set(0u, MC_EXEC | ACT_ON, (uint32_t)trig_j_on);
    trig_j();
    trig_clear();

    trig_set(0u, MC_EXEC | ACT_ON, (uint32_t)trig_i_on);
    trig_set(1u, MC_EXEC | ACT_OFF, (uint32_t)trig_i_off);
    arm_soft();
    trig_i(&MSIP);
    trig_clear();
}

/*
 * trTeControl written in a loop, by a store or by an AMO: with tracing
 * off until the last iteration (on), or on until it (off) -- started and
 * stopped from a translated block, which ends at the instruction, so the
 * trace starts and stops where the interpreter's does.
 */
__attribute__((noinline)) static void te_in_loop(uint32_t last, uint32_t others)
{
    for (int i = 0; i < 64; i++) {
        TE(0x000) = (i == 63) ? last : others;
    }
}

__attribute__((noinline)) static void te_amo_loop(uint32_t last, uint32_t others)
{
    for (int i = 0; i < 64; i++) {
        __asm__ volatile("amoswap.w zero, %0, (%1)"
                         :
                         : "r"((i == 63) ? last : others), "r"(&TE(0x000))
                         : "memory");
    }
}

/*
 * Run once before tracing starts and once while it traces, with no PMP
 * write between (which flushes every block): the second call must not
 * find the blocks the first built, which report nothing. Its count is
 * read from a volatile, or GCC, seeing a pure function called twice with
 * one constant, keeps the first call's result and drops the second.
 */
static volatile int g_spins = ETRACE_N;

__attribute__((noinline)) static int spin(int n)
{
    int acc = 1;

    for (int i = 0; i < n; i++) {
        acc = ((acc & 1) != 0) ? 3 * acc + 1 : acc >> 1;
        if (acc == 1) {
            acc = i + 7;
        }
    }
    return acc;
}

static void traps(void)
{
    register uint32_t a7 __asm__("a7") = 0x7777u; /* no semihosting call */

    __asm__ volatile("ecall" : : "r"(a7) : "memory");
    __asm__ volatile("csrrs x0, 0x7FF, x0" : : : "memory"); /* no such CSR */
    __asm__ volatile("ecall" : : "r"(a7) : "memory");
}

int main(void)
{
    uint32_t impl;
    uint32_t te_impl;

    __asm__ volatile("csrw mtvec, %0" : : "r"((uint32_t)&etrace_trap));

    RAM(0x000) = RAM_ACTIVE;
    impl = RAM(0x004);
    RAM(0x010) = (uint32_t)&g_buf[0];
    RAM(0x018) = (uint32_t)&g_buf[4095];
    RAM(0x020) = (uint32_t)&g_buf[0];
    RAM(0x000) = RAM_ACTIVE | RAM_ENABLE;

    TE(0x000) = TE_ACTIVE;
    te_impl = TE(0x004);
    impl |= te_impl << 16;
    int r = spin(g_spins);
    te_in_loop(TE_ACTIVE | TE_ENABLE | TE_INST_TRACING, TE_ACTIVE | TE_ENABLE);

    arm_soft();
    r += work(ETRACE_N);
    r += spin(g_spins);
    traps();
    to_user();
    arm_soft();
    r += work2(ETRACE_N);

    te_amo_loop(TE_ACTIVE | TE_ENABLE, TE_ACTIVE | TE_ENABLE | TE_INST_TRACING);

    /* A second session, started by an AMO and stopped by a store: each
     * writer starts one, where its block must end. */
    te_amo_loop(TE_ACTIVE | TE_ENABLE | TE_INST_TRACING, TE_ACTIVE | TE_ENABLE);
    r += spin(g_spins);
    te_in_loop(TE_ACTIVE | TE_ENABLE, TE_ACTIVE | TE_ENABLE | TE_INST_TRACING);

    const uint32_t acts = trig_actions();

    trig_sessions();
    const uint32_t tc = TE(0x000);

    TE(0x000) = TE_ACTIVE;
    RAM(0x000) = RAM_ACTIVE; /* the sink disabled: flushed */

    const uint32_t wp = RAM(0x020);
    uint32_t instret;

    /* the count a JIT keeps for a block, a store that ended one included */
    __asm__ volatile("csrr %0, minstret" : "=r"(instret));

    ps_("ETRACE-BEGIN impl=");
    phex(impl, 8);
    ps_(" te=");
    phex(te_impl, 8);
    ps_(" start=");
    phex((uint32_t)&g_buf[0], 8);
    ps_(" wp=");
    phex(wp, 8);
    ps_(" result=");
    phex((uint32_t)r, 8);
    ps_(" traps=");
    phex(g_traps, 8);
    ps_(" irqs=");
    phex(g_irqs, 8);
    ps_(" instret=");
    phex(instret, 8);
    ps_(" acts=");
    phex(acts, 6);
    ps_(" tc=");
    phex(tc, 8);
    ps_(" sessions=8");
    ps_trig(3, trig_c_on, trig_c_off, 5u);
    ps_trig(4, trig_d_on, trig_d_off, 0u);
    ps_trig(5, trig_f_one, trig_f_one, 0u);
    ps_trig(6, trig_h_on, trig_h_off, 1u);
    ps_trig(7, trig_j_on, trig_j_loop, 0u);
    ps_trig(8, trig_i_on, trig_i_off, 0u);
    pc_('\n');

    const uint8_t *const p = (const uint8_t *)&g_buf[0];
    const uint32_t n = ((wp & 1u) != 0u) ? sizeof(g_buf) : (wp & ~3u) - (uint32_t)&g_buf[0];

    for (uint32_t i = 0; i < n; i++) {
        phex(p[i], 2);
        if ((i % 32u) == 31u || i + 1u == n) {
            pc_('\n');
        }
    }
    ps_("ETRACE-END\n");
    return (g_traps == 7u && g_irqs == 3u) ? 0 : 1;
}
