/* SPDX-License-Identifier: Apache-2.0 */
/*
 * dbg.c - debug events with no debugger to take them: BKPT, the breakpoint unit, the
 * DWT's watchpoints and DebugMonitor, which steps, asked of a Cortex-M7, an M33 and an
 * M55 (docs/frontend/armv7m.md).
 *
 * A probe that is there has the events (DHCSR.C_DEBUGEN), and only it can say that it
 * is not: run.py writes the register once this says that it waits. Each exception is
 * five words of a line: its number, the address that it returns to from dbg.S's start,
 * r1, which counts what the instructions have done, and DFSR and DEMCR's four bits in
 * one, with HFSR's. What is not in dbg.S is at `ffffffff`.
 */
#include "diff.h"

#include <stdbool.h>

#define REG(a) (*(volatile uint32_t *)(a))
#define REG8(a) (*(volatile uint8_t *)(a))

#define ICSR REG(0xE000ED04u)
#define VTOR REG(0xE000ED08u)
#define SHPR8(n) REG8(0xE000ED14u + (n)) /* n: the exception */
#define SHCSR REG(0xE000ED24u)
#define CFSR REG(0xE000ED28u)
#define HFSR REG(0xE000ED2Cu)
#define DFSR REG(0xE000ED30u)
#define BFAR REG(0xE000ED38u)
#define DHCSR REG(0xE000EDF0u)
#define DCRDR REG(0xE000EDF8u)
#define DEMCR REG(0xE000EDFCu)
#define NVIC_ISER0 REG(0xE000E100u)
#define NVIC_ICER0 REG(0xE000E180u)
#define NVIC_ICPR0 REG(0xE000E280u)
#define NVIC_IPR8(n) REG8(0xE000E400u + (n))

#define MON_EN (1u << 16)
#define MON_PEND (1u << 17)
#define MON_STEP (1u << 18)
#define MON_REQ (1u << 19)
#define TRCENA (1u << 24)

#define FP_CTRL REG(0xE0002000u)
#define FP_REMAP REG(0xE0002004u)
#define FP_COMP(n) REG(0xE0002008u + 4u * (n))
#define FP_LAR REG(0xE0002FB0u)
#define FP_LSR REG(0xE0002FB4u)
#define FP_ON 3u
#define FP_OFF 2u

#define DWT_CTRL REG(0xE0001000u)
#define DWT_CYCCNT REG(0xE0001004u)
#define DWT_COMP(n) REG(0xE0001020u + 16u * (n))
#define DWT_MASK(n) REG(0xE0001024u + 16u * (n))
#define DWT_FUNCTION(n) REG(0xE0001028u + 16u * (n))
#define DWT_LAR REG(0xE0001FB0u)
#define MATCHED (1u << 24)
#define UNLOCK 0xC5ACCE55u

#if defined(__ARM_ARCH_8M_MAIN__)
#define V8 1
#define F(match, size) ((match) | 1u << 4 | (size) << 10)
#define AT_PC F(2u, 1u)
#define ON_READ F(6u, 2u)
#define ON_WRITE F(5u, 2u)
#define ON_BOTH F(4u, 2u)
#define ON_CYCLE F(1u, 0u)
#else
#define V8 0
#define AT_PC 4u
#define ON_READ 5u
#define ON_WRITE 6u
#define ON_BOTH 7u
#define ON_CYCLE (4u | 1u << 7)
#endif

/* Turns without a debugger before it is believed: run.py's --define for a part that is
 * quicker than 16 MHz, and one in the emulator, which has none. */
#ifndef DBG_QUIET
#define DBG_QUIET 0x200000u
#endif

/* Where each watchpoint's event came, which is not compared: --define DBG_MOMENTS=1. */
#ifndef DBG_MOMENTS
#define DBG_MOMENTS 0
#endif

/* An M55's performance counters, and who says that it is one. */
#define M55 (((REG(0xE000ED00u) >> 4) & 0xFFFu) == 0xD22u)
#define UMON_EN (1u << 21)
#define PMU_COUNT(n) REG(0xE0003000u + 4u * (n))
#define PMU_CCNTR REG(0xE000307Cu)
#define PMU_TYPE(n) REG(0xE0003400u + 4u * (n))
#define PMU_ENABLE REG(0xE0003C00u)
#define PMU_DISABLE REG(0xE0003C20u)
#define PMU_INTENSET REG(0xE0003C40u)
#define PMU_INTENCLR REG(0xE0003C60u)
#define PMU_OVSCLR REG(0xE0003C80u)
#define PMU_CTRL REG(0xE0003E04u)
#define FPCCR REG(0xE000EF34u)
#define CPACR REG(0xE000ED88u)

#define barrier() __asm__ volatile("dsb\n isb" ::: "memory")

typedef uint32_t q_t(uint32_t addr);
extern q_t q_line, q_bkpt, q_bkpt_it, q_it, q_svc, q_udf, q_branch, q_loop, q_ldr, q_str,
    q_str_dsb, q_ldr_dsb, q_str_isb, q_ldm, q_stm, q_str_masked, q_pc, q_pc_alone, q_stepped,
    q_step_mask, q_step_svc, q_step_udf, q_step_bkpt, q_step_wfi, q_step_irq, q_spin,
    q_count, q_float, q_user;
extern uint32_t dbg_ask(q_t *q, uint32_t addr);
extern char dbg_out[];
uint32_t dbg_sp;
extern char dbg_code[], dbg_store_a[], dbg_hard[], dbg_entry[], dbg_tiny[], dbg_tiny_skip[], dbg_storing[];
extern char q_line_a[], q_line_w[], q_line_b[], q_bkpt_a[], q_it_i[], q_it_a[], q_it_b[],
    q_it_c[], q_it_d[], q_svc_a[], q_udf_a[], q_branch_a[], q_branch_b[], q_loop_a[], q_pc_a[],
    q_pc_b[], q_pc_alone_a[], q_str_masked_a[], q_str_masked_b[], dbg_tiny2[], q_ldr_a[], q_str_a[], q_ldr_dsb_a[], q_str_dsb_a[],
    q_str_isb_a[], q_ldm_a[], q_stm_a[], q_spin_a[], q_count_a[], q_user_a[], q_user_b[],
    dbg_back[];

static uint32_t vectors[16 + 32] __attribute__((aligned(512)));
static volatile uint32_t buf[16] __attribute__((aligned(32)));

/* ---- a line a question ---- */

static uint32_t said[300];
static volatile uint32_t nsaid;

static void say(uint32_t v)
{
    if (nsaid < sizeof(said) / sizeof(said[0])) {
        said[nsaid++] = v;
    }
}

static void put_s(const char *s)
{
    while (*s != '\0') {
        diff_putc(*s++);
    }
}

static void put_x(uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        diff_putc("0123456789abcdef"[(v >> i) & 0xFu]);
    }
}

static void line(const char *name)
{
    put_s("t ");
    put_s(name);
    for (uint32_t i = 0u; i < nsaid; i++) {
        diff_putc(' ');
        put_x(said[i]);
    }
    diff_putc('\n');
    nsaid = 0u;
}

/* ---- the handlers ---- */

static uint32_t from(uint32_t pc)
{
    const uint32_t off = pc - (uint32_t)dbg_code;

    return off < 0x1000u ? off : 0xFFFFFFFFu;
}

static struct {
    uint32_t skip;  /* what the frame's pc is moved by, each time               */
    uint32_t at;    /* ...or there alone                                       */
    uint32_t times; /* the breakpoints and watchpoints go off after as many     */
    uint32_t steps; /* and the stepping, which each is until then               */
    uint32_t bkpt;  /* a BKPT in the handler itself, its number                 */
    uint32_t access; /* what a watchpoint is of, which it is behind             */
    uint32_t store; /* an address that it writes to                             */
    uint32_t n;
    uint32_t all;   /* of every exception: a question ends somewhere             */
} volatile todo;

static void off(void)
{
    FP_CTRL = FP_OFF;
    for (uint32_t i = 0u; i < 4u; i++) {
        DWT_FUNCTION(i) = 0u;
    }
}

void dbg_handler(uint32_t *frame, uint32_t excret, uint32_t exc);
void dbg_handler(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    const uint32_t demcr = DEMCR;
    const uint32_t dfsr = DFSR;
    const bool when = (dfsr & 0x24u) != 0u && DBG_MOMENTS == 0;

    say(exc);
    if (when) {
        /* A watchpoint's: when it comes is the pipeline's, and not before what it is of. */
        say(frame[6] > todo.access && frame[6] < todo.access + 0x60u ? 0xD0000000u
                                                                       : 0xDEADDEADu);
        say(0u);
    } else {
        say(from(frame[6]));
        /* A handler's is the compiler's, or what its entry left, which is unknown. */
        say((excret & 8u) != 0u ? frame[1] : 0u);
    }
    say((DFSR & 0xFFFFu) | ((demcr >> 16) & 0xFu) << 16 |
        (when ? 0u : ((frame[7] >> 25) & 3u) << 24 | ((frame[7] >> 10) & 0x3Fu) << 26));
    say(HFSR | (CFSR != 0u ? 1u : 0u));
    DFSR = DFSR;
    HFSR = HFSR;
    CFSR = CFSR;
    if (exc == 12u || exc == 3u || exc == 6u) {
        frame[6] += todo.at == 0u || (todo.at == frame[6] && (dfsr & 2u) != 0u) ? todo.skip : 0u;
    }
    if (exc == todo.bkpt) {
        todo.bkpt = 0u;
        __asm__ volatile("bkpt #2"); /* and the fault's skip is over it */
    }
    if (exc == 12u) {
        todo.n++;
        if (todo.steps != 0u) {
            /* No further than what both images have at one place. */
            const bool on = todo.n < todo.steps && from(frame[6]) != 0xFFFFFFFFu;

            DEMCR = (DEMCR & ~MON_STEP) | (on ? MON_STEP : 0u);
            FP_COMP(0) = 0u; /* which began it */
        }
        if (todo.n >= todo.times) {
            off();
        }
    }
    if (todo.store != 0u) {
        REG(todo.store) = 1u;
    }
    if (++todo.all >= 48u && (excret & 8u) != 0u) {
        off();
        DEMCR &= ~MON_STEP;
        frame[6] = (uint32_t)dbg_out & ~1u;
        frame[7] = 1u << 24;
    }
    barrier();
}

static void begin(void)
{
    todo.skip = 0u;
    todo.at = 0u;
    todo.times = 1u;
    todo.steps = 0u;
    todo.bkpt = 0u;
    todo.store = 0u;
    todo.access = 0u;
    todo.n = 0u;
    todo.all = 0u;
    SHPR8(11) = 0xC0u;
    SHPR8(12) = 0x40u;
    SHPR8(6) = 0x80u;
    vectors[11] = (uint32_t)dbg_entry + 1u;
    DFSR = 0x3Fu;
    HFSR = 0xFFFFFFFFu;
    CFSR = 0xFFFFFFFFu;
    buf[0] = 1u;
    for (uint32_t i = 0u; i < 8u; i++) {
        FP_COMP(i) = 0u;
    }
    DEMCR = TRCENA | MON_EN;
    barrier();
}

static void end(const char *name, uint32_t r)
{
    off();
    DEMCR = TRCENA;
    barrier();
    __asm__ volatile("msr basepri, %0\n cpsie i\n isb" ::"r"(0u));
    say(0xEEEEEEEEu);
    say(r);
    say((DFSR & 0xFFFFu) | ((DEMCR >> 16) & 0xFu) << 16);
    line(name);
}

static void basepri(uint32_t v)
{
    __asm__ volatile("msr basepri, %0\n isb" ::"r"(v));
}

/* ---- registers ---- */

static void registers(void)
{
    say(DFSR & 0xFFFFFFE0u); /* of which the rest is what came before */
    say(FP_CTRL & ~1u);
    say(FP_REMAP);
    say(DWT_CTRL);
    line("ids");

    /* The M7's lock, which a reset leaves as it was: open at power-on alone. */
    FP_LAR = 0u;
    barrier();
    say(FP_LSR);
    FP_LAR = UNLOCK;
    barrier();
    say(FP_LSR);
    line("fp-lsr");

    __asm__ volatile("cpsid i");
    DEMCR = 0xFFFFFFFFu;
    barrier();
    say(DEMCR);
    say(ICSR);
    DEMCR = 0u;
    barrier();
    say(DEMCR);
    say(ICSR);
    DEMCR = TRCENA | MON_REQ;
    barrier();
    say(DEMCR);
    DEMCR = TRCENA;
    barrier();
    line("demcr");
    __asm__ volatile("cpsie i");

    FP_LAR = UNLOCK;
    FP_CTRL = FP_ON;
    say(FP_CTRL);
    FP_CTRL = 0u; /* without the key */
    say(FP_CTRL);
    FP_CTRL = 0xFFFFFFFEu;
    say(FP_CTRL);
    FP_CTRL = FP_OFF;
    say(FP_CTRL);
    FP_REMAP = 0xFFFFFFFFu;
    say(FP_REMAP);
    line("fp-ctrl");
    for (uint32_t i = 0u; i < 12u; i++) {
        FP_COMP(i) = 0xFFFFFFFFu;
        say(FP_COMP(i));
        FP_COMP(i) = 0xFFFFFFFEu;
        say(FP_COMP(i));
        FP_COMP(i) = 0u;
        say(FP_COMP(i));
    }
    line("fp-comp");

    /* The lock that an M7's has. */
    FP_LAR = 0u;
    say(FP_LSR);
    FP_COMP(1) = 0x1235u;
    say(FP_COMP(1));
    FP_CTRL = FP_ON;
    say(FP_CTRL);
    FP_LAR = UNLOCK;
    say(FP_LSR);
    FP_CTRL = FP_OFF;
    FP_COMP(1) = 0u;
    line("fp-lock");

    DHCSR = 0xA05F000Eu; /* C_HALT and its neighbours, which need C_DEBUGEN; but for
                         * the three that are cleared by being read, and one of a tool's going */
    barrier();
    say(DHCSR & 0xF8FF003Fu);
    DHCSR = 0xA05F0001u;
    barrier();
    say(DHCSR & 0xF8FF003Fu);
    DHCSR = 0xA05F0000u;
    barrier();
    say(DHCSR & 0xF8FF003Fu);
    DCRDR = 0x12345678u;
    say(DCRDR);
    line("dhcsr");
}

/* ---- BKPT ---- */

static void breakpoints(void)
{
    uint32_t r;

    begin();
    todo.skip = 2u;
    end("bkpt", dbg_ask(q_bkpt, 0u));
    begin();
    todo.skip = 2u;
    end("bkpt-it", dbg_ask(q_bkpt_it, 0u));
    begin();
    todo.skip = 2u;
    basepri(0x40u);
    end("bkpt-basepri", dbg_ask(q_bkpt, 0u));
    begin();
    todo.skip = 2u;
    basepri(0x80u);
    end("bkpt-basepri-below", dbg_ask(q_bkpt, 0u));
    begin();
    todo.skip = 2u;
    __asm__ volatile("cpsid i\n isb");
    end("bkpt-primask", dbg_ask(q_bkpt, 0u));

    /* In a handler: of a lower priority, of the same, and in DebugMonitor's. */
    begin();
    todo.skip = 2u;
    todo.bkpt = 11u;
    end("bkpt-in-svc", dbg_ask(q_svc, 0u));
    begin();
    todo.skip = 2u;
    todo.bkpt = 11u;
    SHPR8(11) = 0x40u;
    barrier();
    end("bkpt-in-svc-same", dbg_ask(q_svc, 0u));
    /* Of a lower one by what PRIGROUP makes a subpriority, and then by the group. */
    for (uint32_t group = 5u; group >= 4u; group--) {
        begin();
        todo.skip = 2u;
        todo.bkpt = 11u;
        SHPR8(11) = 0x60u;
        REG(0xE000ED0Cu) = 0x05FA0000u | group << 8;
        barrier();
        end(group == 5u ? "bkpt-in-svc-sub" : "bkpt-in-svc-group", dbg_ask(q_svc, 0u));
        REG(0xE000ED0Cu) = 0x05FA0000u;
        barrier();
    }
    begin();
    todo.skip = 2u;
    todo.bkpt = 12u;
    end("bkpt-in-monitor", dbg_ask(q_bkpt, 0u));

    /* MON_PEND, which asks for no MON_EN, held off and let go, and taken back. */
    begin();
    DEMCR = TRCENA | MON_PEND;
    barrier();
    end("pend", 0u);
    begin();
    __asm__ volatile("cpsid i\n isb");
    DEMCR = TRCENA | MON_PEND;
    barrier();
    say(ICSR);
    say(DEMCR);
    DEMCR = TRCENA;
    barrier();
    say(ICSR);
    DEMCR = TRCENA | MON_PEND | MON_REQ;
    barrier();
    __asm__ volatile("cpsie i\n isb");
    say(ICSR);
    end("pend-masked", 0u);
    begin();
    r = SHCSR;
    say(r & (1u << 8));
    end("active", r & 0u);
}

/* ---- the breakpoint unit ---- */

static void at(uint32_t n, const char *where)
{
#if V8
    FP_COMP(n) = (uint32_t)where | 1u;
#else
    /* Version 2 has every address in one field, and version 1 a word and its halves. */
    if ((FP_CTRL >> 28) != 0u) {
        FP_COMP(n) = (uint32_t)where | 1u;
    } else {
        FP_COMP(n) = ((uint32_t)where & 0x1FFFFFFCu) | (((uint32_t)where & 2u) ? 2u << 30 : 1u << 30) | 1u;
    }
#endif
    FP_CTRL = FP_ON;
    barrier();
}

static void unit(const char *name, q_t *q, const char *where)
{
    begin();
    at(0u, where);
    end(name, dbg_ask(q, 0u));
}

static void units(void)
{
    unit("fp-line", q_line, q_line_a);
    unit("fp-wide", q_line, q_line_w);
    unit("fp-wide-half", q_line, q_line_w + 2);
    unit("fp-after-wide", q_line, q_line_b);
    unit("fp-it", q_it, q_it_i);
    unit("fp-it-1", q_it, q_it_a);
    unit("fp-it-2", q_it, q_it_b);
    unit("fp-it-3", q_it, q_it_c);
    unit("fp-it-4", q_it, q_it_d);
    unit("fp-svc", q_svc, q_svc_a);
    unit("fp-branch", q_branch, q_branch_a);
    unit("fp-return", q_branch, q_branch_b);

    begin();
    at(0u, q_bkpt_a);
    todo.skip = 2u;
    end("fp-bkpt", dbg_ask(q_bkpt, 0u));
    begin();
    at(0u, q_udf_a);
    todo.skip = 2u;
    end("fp-udf", dbg_ask(q_udf, 0u));
    begin();
    at(0u, q_line_a);
    todo.times = 3u;
    end("fp-again", dbg_ask(q_line, 0u));
    begin();
    at(0u, q_loop_a);
    todo.times = 2u;
    todo.skip = 2u;
    end("fp-loop", dbg_ask(q_loop, 0u));
    begin();
    at(0u, q_line_a);
    at(3u, q_line_w);
    todo.times = 2u;
    todo.skip = 2u;
    end("fp-two", dbg_ask(q_line, 0u));
    begin();
    at(2u, q_line_a);
    FP_CTRL = FP_OFF;
    barrier();
    end("fp-off", dbg_ask(q_line, 0u));
    begin();
    at(0u, q_line_a);
    FP_COMP(0) &= ~1u;
    barrier();
    end("fp-comp-off", dbg_ask(q_line, 0u));

    /* With nobody who takes it. */
    begin();
    at(0u, q_line_a);
    DEMCR = TRCENA;
    barrier();
    todo.skip = 2u;
    end("fp-no-monitor", dbg_ask(q_line, 0u));
    begin();
    at(0u, q_line_a);
    DEMCR = 0u;
    barrier();
    todo.skip = 2u;
    end("fp-no-trcena", dbg_ask(q_line, 0u));
    begin();
    at(0u, q_line_a);
    todo.skip = 2u;
    basepri(0x40u);
    end("fp-basepri", dbg_ask(q_line, 0u));
    begin();
    at(0u, q_line_a);
    basepri(0x80u);
    end("fp-basepri-below", dbg_ask(q_line, 0u));
    begin();
    at(0u, q_line_a);
    todo.skip = 2u;
    __asm__ volatile("cpsid i\n isb");
    end("fp-primask", dbg_ask(q_line, 0u));

    /* A handler's first instruction, below DebugMonitor and not. */
    begin();
    vectors[11] = (uint32_t)dbg_tiny | 1u;
    barrier();
    at(0u, dbg_tiny);
    end("fp-handler", dbg_ask(q_svc, 0u));
    begin();
    vectors[11] = (uint32_t)dbg_tiny | 1u;
    SHPR8(11) = 0x40u;
    barrier();
    at(0u, dbg_tiny);
    todo.skip = 4u;
    end("fp-handler-same", dbg_ask(q_svc, 0u));
    begin();
    at(0u, dbg_entry);
    todo.times = 2u;
    todo.skip = 2u;
    end("fp-own-handler", dbg_ask(q_bkpt, 0u));
}

/* ---- the DWT's ---- */

static uint32_t matched(uint32_t n)
{
    return (DWT_FUNCTION(n) >> 24) & 1u;
}

static void watch(uint32_t n, uint32_t what, uint32_t where)
{
    DWT_COMP(n) = where;
#if !V8
    DWT_MASK(n) = 0u;
#endif
    DWT_FUNCTION(n) = what;
    (void)matched(n);
    barrier();
}

static void watchpoint(const char *name, q_t *q, const char *access, uint32_t what,
                       uint32_t where)
{
    begin();
    todo.access = (uint32_t)access;
    watch(1u, what, where);
    end(name, dbg_ask(q, (uint32_t)buf));
}

static void watchpoints(void)
{
    const uint32_t b = (uint32_t)buf;

    watchpoint("dwt-read", q_ldr, q_ldr_a, ON_READ, b);
    watchpoint("dwt-read-dsb", q_ldr_dsb, q_ldr_dsb_a, ON_READ, b);
    watchpoint("dwt-write", q_str, q_str_a, ON_WRITE, b);
    watchpoint("dwt-write-dsb", q_str_dsb, q_str_dsb_a, ON_WRITE, b);
    watchpoint("dwt-write-isb", q_str_isb, q_str_isb_a, ON_WRITE, b);
    watchpoint("dwt-both-read", q_ldr, q_ldr_a, ON_BOTH, b);
    watchpoint("dwt-both-write", q_str, q_str_a, ON_BOTH, b);
    watchpoint("dwt-not-read", q_str, q_str_a, ON_READ, b);
    watchpoint("dwt-not-there", q_str, q_str_a, ON_BOTH, b + 4u);
    watchpoint("dwt-ldm-first", q_ldm, q_ldm_a, ON_READ, b);
    watchpoint("dwt-ldm-third", q_ldm, q_ldm_a, ON_READ, b + 8u);
    watchpoint("dwt-stm-second", q_stm, q_stm_a, ON_WRITE, b + 4u);
    watchpoint("dwt-pc", q_pc, q_pc_a, AT_PC, (uint32_t)q_pc_a);
    watchpoint("dwt-pc-alone", q_pc_alone, q_pc_alone_a, AT_PC, (uint32_t)q_pc_alone_a);
    watchpoint("dwt-pc-it", q_it, q_it_b, AT_PC, (uint32_t)q_it_b);

    /* Nobody takes it: is it lost, and what says that it was? */
    begin();
    watch(1u, ON_WRITE, b);
    DEMCR = TRCENA;
    barrier();
    (void)dbg_ask(q_str_isb, b);
    say(matched(1u));
    say(DFSR);
    DEMCR = TRCENA | MON_EN;
    barrier();
    end("dwt-no-monitor", 0u);
    begin();
    todo.access = (uint32_t)q_str_masked_b;
    watch(1u, ON_WRITE, b);
    end("dwt-masked", dbg_ask(q_str_masked, b));
    begin();
    watch(1u, ON_WRITE, b);
    basepri(0x40u);
    (void)dbg_ask(q_str_isb, b);
    say(matched(1u));
    say(DEMCR);
    basepri(0u);
    barrier();
    end("dwt-basepri", 0u);
    /* In a handler of a lower priority, and of the same. */
    begin();
    todo.access = (uint32_t)dbg_store_a;
    vectors[11] = (uint32_t)dbg_storing | 1u;
    barrier();
    watch(1u, ON_WRITE, b);
    end("dwt-in-svc", dbg_ask(q_svc, b));
    begin();
    todo.access = (uint32_t)dbg_store_a;
    vectors[11] = (uint32_t)dbg_storing | 1u;
    SHPR8(11) = 0x40u;
    barrier();
    watch(1u, ON_WRITE, b);
    end("dwt-in-svc-same", dbg_ask(q_svc, b));
    /* By DebugMonitor itself. */
    begin();
    todo.skip = 2u;
    todo.store = b;
    todo.times = 9u;
    watch(1u, ON_WRITE, b);
    end("dwt-in-monitor", dbg_ask(q_bkpt, b));
    /* Two at once. */
    begin();
    todo.access = (uint32_t)q_str_isb_a;
    watch(1u, ON_WRITE, b);
    watch(2u, ON_BOTH, b);
    end("dwt-two", dbg_ask(q_str_isb, b));
}

/* The cycle counter's comparator, a range of pcs, and whether a frame is said to be one
 * that DebugMonitor could have been taken for. */
static void other_events(void)
{
    begin();
    todo.access = (uint32_t)q_spin_a - 2u;
    DWT_CYCCNT = 0u;
    DWT_COMP(0) = 600u;
    DWT_FUNCTION(0) = ON_CYCLE;
    (void)matched(0u);
    DWT_CTRL = 1u;
    (void)dbg_ask(q_spin, 0u);
    say(matched(0u));
    DWT_CTRL = 0u;
    end("dwt-cycle", todo.n);
    begin();
    DWT_CYCCNT = 0u;
    DWT_COMP(0) = 600u;
    DWT_FUNCTION(0) = ON_CYCLE;
    (void)matched(0u);
    basepri(0x40u);
    DWT_CTRL = 1u;
    (void)dbg_ask(q_spin, 0u);
    say(matched(0u));
    DWT_CTRL = 0u;
    end("dwt-cycle-masked", todo.n);
#if V8
    begin();
    /* Again after each return, every sixth instruction or so: once will do. */
    todo.access = (uint32_t)q_count_a;
    DWT_COMP(0) = (uint32_t)q_count_a + 8u;
    DWT_COMP(1) = (uint32_t)q_count_a + 308u;
    DWT_FUNCTION(1) = 3u | 1u << 10;
    DWT_FUNCTION(0) = AT_PC;
    (void)matched(0u);
    (void)matched(1u);
    barrier();
    (void)dbg_ask(q_count, 0u);
    say(matched(0u));
    say(matched(1u));
    end("dwt-range", todo.n);
#endif
    for (uint32_t i = 0u; i < 3u; i++) {
        static const char *const k_name[] = {"monrdy", "monrdy-off", "monrdy-masked"};

        begin();
        CPACR |= 0xFu << 20;
        FPCCR = 0xC0000000u;
        if (i == 1u) {
            DEMCR = TRCENA;
        }
        barrier();
        basepri(i == 2u ? 0x40u : 0u);
        SHPR8(11) = 0x20u;
        (void)dbg_ask(q_float, 0u);
        end(k_name[i], FPCCR & 0x1FFu);
    }
}

/* ---- an M55's own ---- */

/* `ticks` from now: INST_RETIRED in the first counter, or the cycles. */
static void counter(uint32_t which, uint32_t ticks)
{
    PMU_CTRL = 0u;
    PMU_DISABLE = 0xFFFFFFFFu;
    PMU_INTENCLR = 0xFFFFFFFFu;
    PMU_OVSCLR = 0xFFFFFFFFu;
    PMU_TYPE(0) = 0x0008u;
    PMU_COUNT(0) = 0x10000u - ticks;
    PMU_CCNTR = 0u - ticks;
    PMU_INTENSET = which;
    PMU_ENABLE = which;
    barrier();
    PMU_CTRL = 1u;
}

static void counted(const char *name, uint32_t which, uint32_t ticks, uint32_t demcr,
                    uint32_t mask)
{
    begin();
    todo.access = (uint32_t)q_spin_a - 16u;
    DEMCR = demcr;
    barrier();
    basepri(mask);
    counter(which, ticks);
    (void)dbg_ask(q_spin, 0u);
    PMU_CTRL = 0u;
    barrier();
    say(PMU_OVSCLR);
    say((DEMCR >> 16) & 0xFu);
    say(DFSR);
    todo.access = 0u;
    PMU_DISABLE = 0xFFFFFFFFu;
    PMU_INTENCLR = 0xFFFFFFFFu;
    DEMCR = TRCENA; /* what waits is not to come here */
    barrier();
    end(name, todo.n);
}

static void counters(void)
{
    counted("pmu-inst", 1u, 400u, TRCENA | MON_EN, 0u);
    counted("pmu-cycles", 1u << 31, 400u, TRCENA | MON_EN, 0u);
    counted("pmu-masked", 1u, 400u, TRCENA | MON_EN, 0x40u);
    counted("pmu-no-monitor", 1u, 400u, TRCENA, 0u);

    /* DebugMonitor for the unprivileged alone. */
    for (uint32_t i = 0u; i < 3u; i++) {
        static const char *const k_name[] = {"umon-bkpt", "umon-fp", "umon-privileged"};

        begin();
        vectors[11] = (uint32_t)dbg_back | 1u;
        DEMCR = TRCENA | UMON_EN ;
        barrier();
        todo.skip = 2u;
        todo.times = 2u;
        if (i == 1u) {
            at(0u, q_user_b);
        }
        if (i == 2u) {
            at(0u, q_line_a);
            end(k_name[i], dbg_ask(q_line, 0u));
        } else {
            end(k_name[i], dbg_ask(q_user, 0u));
        }
    }
}

/* ---- a step at a time ---- */

/* The first event is what turns it on: the monitor is what it is asked in. */
static void stepped(const char *name, q_t *q, uint32_t addr, uint32_t steps)
{
    begin();
    todo.steps = steps;
    at(0u, (const char *)((uint32_t)q & ~1u));
    end(name, dbg_ask(q, addr));
}

static void steps(void)
{
    const uint32_t b = (uint32_t)buf;

    stepped("step", q_stepped, b, 40u);
    stepped("step-few", q_stepped, b, 5u);
    stepped("step-mask", q_step_mask, b, 20u);
    stepped("step-svc", q_step_svc, b, 20u);
    begin();
    vectors[11] = (uint32_t)dbg_tiny | 1u;
    barrier();
    todo.steps = 12u;
    at(0u, (const char *)((uint32_t)q_step_svc & ~1u));
    end("step-svc-tiny", dbg_ask(q_step_svc, b));
    begin();
    vectors[11] = (uint32_t)dbg_tiny | 1u;
    SHPR8(11) = 0x40u;
    barrier();
    todo.steps = 12u;
    at(0u, (const char *)((uint32_t)q_step_svc & ~1u));
    end("step-svc-same", dbg_ask(q_step_svc, b));
    stepped("step-wfe", q_step_wfi, b, 12u);
    /* To a fault of a lower priority, and to one of the same. */
    for (uint32_t i = 0u; i < 2u; i++) {
        begin();
        vectors[6] = (uint32_t)dbg_tiny_skip | 1u;
        SHPR8(6) = i == 0u ? 0x80u : 0x40u;
        barrier();
        todo.steps = 12u;
        at(0u, (const char *)((uint32_t)q_step_udf & ~1u));
        end(i == 0u ? "step-udf" : "step-udf-same", dbg_ask(q_step_udf, b));
        vectors[6] = (uint32_t)dbg_entry | 1u;
    }
}

static void steps_irq(void)
{
    const uint32_t ispr = 0xE000E200u;

    for (uint32_t i = 0u; i < 2u; i++) {
        begin();
        NVIC_ICPR0 = 1u;
        vectors[16] = (uint32_t)dbg_tiny | 1u;
        NVIC_IPR8(0) = i == 0u ? 0x80u : 0x40u;
        NVIC_ISER0 = 1u;
        barrier();
        todo.steps = 14u;
        at(0u, (const char *)((uint32_t)q_step_irq & ~1u));
        end(i == 0u ? "step-irq" : "step-irq-same", dbg_ask(q_step_irq, ispr));
        NVIC_ICER0 = 1u;
        NVIC_ICPR0 = 1u;
    }
    /* ...at a breakpoint, and across what is watched: two events of one instruction. */
    begin();
    todo.steps = 8u;
    todo.times = 4u;
    at(0u, (const char *)((uint32_t)q_step_mask & ~1u));
    at(1u, (const char *)(((uint32_t)q_step_mask & ~1u) + 2u));
    end("step-to-fp", dbg_ask(q_step_mask, 0u));
    begin();
    todo.steps = 8u;
    todo.times = 9u;
    at(0u, q_str_isb_a);
    todo.access = (uint32_t)q_str_isb_a;
    watch(1u, ON_WRITE, (uint32_t)buf);
    end("step-dwt", dbg_ask(q_str_isb, (uint32_t)buf));
    /* A step that ends at a BKPT: two events of one instruction. */
    begin();
    todo.steps = 8u;
    todo.skip = 2u;
    todo.at = ((uint32_t)q_step_bkpt & ~1u) + 4u;
    at(0u, (const char *)((uint32_t)q_step_bkpt & ~1u));
    end("step-to-bkpt", dbg_ask(q_step_bkpt, 0u));
}

int main(void);
int main(void)
{
    put_s("DIFF-BEGIN\n");
    for (uint32_t i = 0u; i < sizeof(vectors) / sizeof(vectors[0]); i++) {
        vectors[i] = (uint32_t)dbg_entry | 1u;
    }
    vectors[3] = (uint32_t)dbg_hard | 1u;
    __asm__ volatile("cpsid i");
    VTOR = (uint32_t)vectors;
    barrier();
    __asm__ volatile("cpsie i");
    SHCSR |= 7u << 16;
    DEMCR = TRCENA;
    DWT_LAR = UNLOCK;
    DWT_CTRL = 0u;

    put_s("DBG-WAIT\n");
    /* For as long as the tool takes to go: one that has written it may yet come back. */
    for (uint32_t i = 0u, quiet = 0u; i < 0x4000000u && quiet < DBG_QUIET; i++) {
        quiet = (DHCSR & 1u) != 0u ? 0u : quiet + 1u;
    }
    say(DHCSR & 1u);
    line("debugger");

    registers();
    breakpoints();
    units();
    watchpoints();
    other_events();
    steps();
    steps_irq();
    if (M55) {
        counters();
    }
#ifdef DIFF_BOARD
    /* The emulator ends a guest there, as a debugger would stop it: not compared. */
    begin();
    todo.skip = 2u;
    DEMCR = TRCENA;
    barrier();
    put_s("not asked of the emulator: ");
    end("bkpt-no-monitor", dbg_ask(q_bkpt, 0u));
    say(DHCSR & 1u);
    line("no-debugger-still");
#else
    say(0u);
    line("no-debugger-still");
#endif
    put_s("DIFF-END\n");
    diff_stop();
}
