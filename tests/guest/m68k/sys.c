/* SPDX-License-Identifier: Apache-2.0 */
/*
 * sys.c - a 68000's exceptions, from a program that takes them: what each
 * stacks, where it goes and where it comes back to; user state; the
 * trace; STOP and the console's interrupt.
 *
 * What is expected is the user's manual's, section 6: table 6-2 for the
 * vectors, 6.2.3 and 6.3.8 for what comes before what, and figure 6-7 for
 * a bus error's frame -- but for the pc in that one, which it calls
 * unpredictable: those are what a model of the microcode has
 * (tests/m68k-check/sst.py). Every vector this does not claim names itself and
 * ends the run (start.S).
 */

#include "m68k_guest.h"

extern volatile uint16_t g_frame[8];
extern volatile uint32_t g_sp, g_which, g_count, g_skip, g_next, g_pcs[32];
extern volatile uint32_t g_user_sp, g_traces;
extern volatile uint16_t g_user_sr;
extern volatile uint8_t g_iir;
extern const uint32_t k_traced[];

void h_short(void);
void h_long(void);
void h_trace(void);
void h_uart(void);
void h_back(void);
void call_user(void (*f)(void), uint32_t usp);
void in_user(void);
void traced(void);
uint32_t stop_until_irq(void);

static uint32_t g_checks, g_fails;

static void want(const char *what, uint32_t got, uint32_t expect)
{
    g_checks++;
    if (got != expect) {
        g_fails++;
        puts_("FAIL ");
        puts_(what);
        puts_(": ");
        puthex(got);
        puts_(", want ");
        puthex(expect);
        putch('\n');
    }
}

static uint32_t frame32(unsigned at)
{
    return ((uint32_t)g_frame[at] << 16) | g_frame[at + 1u];
}

/* One instruction that raises, at a label, with the SR before it and the
 * stack pointer it was raised at. */
#define RAISE(insn)                                                            \
    ({                                                                         \
        uint32_t sp_;                                                          \
        __asm__ volatile("lea 1f(%%pc),%%a0\n\t"                               \
                         "move.l %%a0,%0\n\t"                                  \
                         "move.l %%sp,%1\n\t"                                  \
                         "move.w %%sr,%2\n"                                    \
                         "1:\t" insn                                           \
                         : "=m"(g_at), "=d"(sp_), "=m"(g_sr)                   \
                         :                                                     \
                         : "d0", "d1", "d2", "a0", "a1", "cc", "memory");      \
        sp_;                                                                   \
    })

static volatile uint32_t g_at;
static volatile uint16_t g_sr;

/* `next`: the frame's pc is that much past the instruction. */
static void is_short(const char *what, uint32_t sp, uint32_t vector, uint32_t next)
{
    want(what, g_which, vector);
    want("  its pc", frame32(1u), g_at + next);
    want("  its SR", g_frame[0], g_sr);
    want("  its stack", g_sp, sp - 6u);
}

static void traps(void)
{
    uint32_t sp;

    g_count = 0u;

    /* the instruction itself: illegal, privileged, lines A and F */
    g_skip = 2u;
    g_vec[4] = g_vec[10] = g_vec[11] = h_short;
    sp = RAISE("illegal");
    is_short("ILLEGAL", sp, 4u, 0u);
    sp = RAISE(".short 0x4AFB");
    is_short("0x4AFB", sp, 4u, 0u);
    sp = RAISE(".short 0xA123");
    is_short("line A", sp, 10u, 0u);
    sp = RAISE(".short 0xF123");
    is_short("line F", sp, 11u, 0u);

    /* the next one: divide, CHK, TRAPV, TRAP */
    g_skip = 0u;
    g_vec[5] = g_vec[6] = g_vec[7] = g_vec[47] = h_short;
    sp = RAISE("divu.w #0,%%d0");
    want("DIVU by zero", g_which, 5u);
    want("  its pc", frame32(1u), g_at + 4u);
    want("  its stack", g_sp, sp - 6u);
    sp = RAISE("moveq #5,%%d0\n\tchk #4,%%d0");
    want("CHK", g_which, 6u);
    want("  its pc", frame32(1u), g_at + 6u);
    want("  its stack", g_sp, sp - 6u);
    sp = RAISE("move.w #2,%%ccr\n\ttrapv");
    want("TRAPV", g_which, 7u);
    want("  its pc", frame32(1u), g_at + 6u);
    want("  its stack", g_sp, sp - 6u);
    sp = RAISE("trap #15");
    is_short("TRAP #15", sp, 47u, 2u);
    want("exceptions", g_count, 8u);

    /* and what does not raise */
    sp = RAISE("moveq #5,%%d0\n\tchk #5,%%d0\n\tmove.w #0,%%ccr\n\ttrapv");
    want("CHK in bounds, TRAPV without V", g_count, 8u);
}

/* The access word: read, function code 5, supervisor data. */
#define G0_READ 0x10u
#define G0_WORD (0x1Fu)

/* One that is refused an access, and where to go on. */
#define REFUSED(insn, at)                                                      \
    __asm__ volatile("lea 1f(%%pc),%%a1\n\t"                                   \
                     "move.l %%a1,%0\n\t"                                      \
                     "lea 2f(%%pc),%%a1\n\t"                                   \
                     "move.l %%a1,g_next\n"                                    \
                     "1:\t" insn "\n"                                          \
                     "2:"                                                      \
                     : "=m"(g_at)                                              \
                     : "a"(at)                                                 \
                     : "d0", "a1", "cc", "memory")

/* The frame's pc, `past` the instruction, and the word it has of it, which
 * is under the low five bits of the other. */
static void is_group0(uint32_t past, uint32_t word, uint32_t mask)
{
    want("  its pc", frame32(5u), g_at + past);
    want("  the instruction", g_frame[3] & mask, word);
    want("  and over the access", g_frame[0] & 0xFFE0u, g_frame[3] & 0xFFE0u);
}

static void group0(void)
{
    static uint32_t s_long[2];
    const uint32_t odd = (uint32_t)&s_long[0] + 1u;
    const uint32_t nowhere = 0x700000u; /* neither ROM nor RAM */

    g_count = 0u;
    g_vec[2] = g_vec[3] = h_long;

    REFUSED("move.w (%1),%%d0", odd);
    want("a word at an odd address", g_which, 3u);
    want("  the access", g_frame[0] & G0_WORD, G0_READ | 5u);
    want("  the address", frame32(1u), odd);
    is_group0(2u, 0x3010u, 0xFFF8u);

    s_long[0] = 0x11223344u;
    s_long[1] = 0x55667788u;
    REFUSED("move.l #0,(%1)", odd);
    want("a long word stored at one", g_which, 3u);
    want("  the access", g_frame[0] & G0_WORD, 5u);
    is_group0(8u, 0x20BCu, 0xF1FFu);
    want("  nothing stored", s_long[0], 0x11223344u);
    want("  nothing stored after", s_long[1], 0x55667788u);

    REFUSED("move.b (%1),%%d0", nowhere);
    want("a byte where nothing is", g_which, 2u);
    want("  the access", g_frame[0] & G0_WORD, G0_READ | 5u);
    want("  the address", frame32(1u), nowhere);

    REFUSED("move.b #0,0x100.w", 0u);
    want("a store into ROM", g_which, 2u);
    want("  the access", g_frame[0] & G0_WORD, 5u);
    want("  the address", frame32(1u), 0x100u);
    is_group0(6u, 0x11FCu, 0xFFFFu);

    want("exceptions", g_count, 4u);
}

static void user(void)
{
    static uint32_t s_stack[64];
    const uint32_t top = (uint32_t)&s_stack[64];

    g_count = 0u;
    g_vec[8] = h_short;
    g_vec[33] = h_back;
    call_user(in_user, top);
    want("privileged instructions refused in user state", g_count, 10u);
    want("  the last", g_which, 8u);
    want("  its SR: user", g_frame[0] & 0xFF00u, 0u);
    want("MOVE from SR allowed there", g_user_sr & 0xFF00u, 0u);
    want("  on its own stack", g_user_sp, top);
}

static void trace(void)
{
    uint32_t n = 0u;

    g_count = 0u;
    g_traces = 0u;
    g_skip = 0u;
    g_vec[9] = h_trace;
    g_vec[34] = h_short;
    traced();
    while (k_traced[n] != 0u) {
        want("trace", g_pcs[n], k_traced[n]);
        n++;
    }
    want("traces", g_traces, n);
    want("  and the TRAP under them", g_count, 1u);
}

static void stop(void)
{
    uint32_t sr;

    g_count = 0u;
    g_vec[24 + 5] = h_uart;
    sr = stop_until_irq();
    want("STOP: the interrupt that ended it", g_which, 29u);
    want("  the SR it stopped with, in the frame", g_frame[0], 0x2400u);
    want("  the console's reason", g_iir & 15u, 2u);
    want("  and back in it after", sr, 0x2400u);
    want("  once", g_count, 1u);
}

int main(void)
{
    traps();
    group0();
    user();
    trace();
    stop();
    puts_((g_fails == 0u) ? "M68K-SYS-OK " : "M68K-SYS-FAILED ");
    puthex(g_checks);
    putch('\n');
    return g_fails != 0u;
}
