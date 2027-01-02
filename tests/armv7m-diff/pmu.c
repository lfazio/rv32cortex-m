/* SPDX-License-Identifier: Apache-2.0 */
/*
 * pmu.c - what a Cortex-M55's performance counters count, and how their
 * registers answer.
 *
 * Each sequence of pmu.S, and one instruction of each row of the MVE table in each
 * of its sizes (pmugen.py), is run five times between the store that starts the
 * counters and the one that stops them, with eight other events each time. A line
 * is five words, four bits an event, 15 for more.
 *
 * Not asked: what depends on the pipeline or the memories -- cycles, stalls, the
 * caches, accesses by the memory they went to -- and a return that the part had
 * predicted, of which it counts no BR_RETURN_RETIRED.
 */
#include "diff.h"

#define REG(a) (*(volatile uint32_t *)(a))
#define REG16(a) (*(volatile uint16_t *)(a))
#define REG8(a) (*(volatile uint8_t *)(a))

#define CCR REG(0xE000ED14u)
#define VTOR REG(0xE000ED08u)
#define SHCSR REG(0xE000ED24u)
#define SHPR3 REG(0xE000ED20u)
#define CPACR REG(0xE000ED88u)
#define DEMCR REG(0xE000EDFCu)
#define TRCENA (1u << 24)

#define DWT_CTRL REG(0xE0001000u)
#define DWT_CYCCNT REG(0xE0001004u)
#define DWT_COMP(n) REG(0xE0001020u + 16u * (n))
#define DWT_FUNCTION(n) REG(0xE0001028u + 16u * (n))

#define EVCNTR_AT 0xE0003000u
#define EVCNTR(n) REG(EVCNTR_AT + 4u * (n))
#define CCNTR REG(0xE000307Cu)
#define EVTYPER_AT 0xE0003400u
#define EVTYPER(n) REG(EVTYPER_AT + 4u * (n))
#define CNTENSET REG(0xE0003C00u)
#define CNTENCLR REG(0xE0003C20u)
#define INTENSET REG(0xE0003C40u)
#define INTENCLR REG(0xE0003C60u)
#define OVSCLR REG(0xE0003C80u)
#define SWINC REG(0xE0003CA0u)
#define OVSSET REG(0xE0003CC0u)
#define CTRL REG(0xE0003E04u)
#define CTRL_E 1u
#define CTRL_P 2u
#define CTRL_C 4u
#define CTRL_FZO (1u << 9)
#define CYCLES (1u << 31)

#define SW_INCR 0x0000u
#define INST 0x0008u
#define CHAIN 0x001Eu

#include "pmu_words.inc"

extern const struct {
    const uint16_t *from;
    const uint16_t *to;
    const char *text;
} pmu_questions[];

void pmu_go(const void *code, void *buf, const uint32_t *q);
void pmu_fault(void);
void pmu_ret(void);
void pmu_svc(void);
uint32_t pmu_user(uint32_t addr);

volatile uint32_t pmu_off;
volatile uint32_t pmu_cfsr;
uint32_t pmu_sp;

static uint32_t vectors[16] __attribute__((aligned(128)));
static uint32_t buffer[1024] __attribute__((aligned(64)));
static uint32_t lanes[4];
static uint16_t code[40] __attribute__((aligned(32)));

static void barrier(void)
{
    __asm__ volatile("dsb\nisb" ::: "memory");
}

static void put_s(const char *s)
{
    while (*s != '\0') {
        const char c = *s++;

        diff_putc(c == ' ' ? '_' : c);
    }
}

static void begin(const char *name)
{
    diff_putc('t');
    diff_putc(' ');
    put_s(name);
}

static void say(uint32_t v)
{
    diff_putc(' ');
    for (int i = 28; i >= 0; i -= 4) {
        diff_putc("0123456789abcdef"[(v >> i) & 0xFu]);
    }
}

static void end(void)
{
    diff_putc('\n');
}

/* ---- events ---- */

static const uint16_t k_events[5][8] = {
    {0x0000u, 0x0006u, 0x0007u, 0x0008u, 0x0009u, 0x000Au, 0x000Cu, 0x000Du},
    {0x000Eu, 0x000Fu, 0x0021u, 0x0100u, 0x0114u, 0x0200u, 0x0204u, 0x0208u},
    {0x020Cu, 0x0214u, 0x0224u, 0x0228u, 0x0238u, 0x023Cu, 0x0240u, 0x0244u},
    {0x0248u, 0x024Cu, 0x0250u, 0x0254u, 0x0258u, 0x025Cu, 0x0260u, 0x0264u},
    {0x028Cu, 0x0290u, 0x0294u, 0x0298u, 0x02A0u, 0x02A4u, 0x02A8u, 0x02B8u}};

static void stopped(void)
{
    CTRL = 0u;
    CNTENCLR = 0xFFFFFFFFu;
    INTENCLR = 0xFFFFFFFFu;
    OVSCLR = 0xFFFFFFFFu;
}

static void count(const uint16_t *from, uint32_t n, const uint32_t *q)
{
    /* str.w r10,[r12]; dsb; isb -- str.w r11,[r12]; dsb; isb; b.w pmu_back */
    static const uint16_t k_on[] = {0xF8CCu, 0xA000u, 0xF3BFu, 0x8F4Fu,
                                    0xF3BFu, 0x8F6Fu};
    static const uint16_t k_off[] = {0xF8CCu, 0xB000u, 0xF3BFu, 0x8F4Fu,
                                     0xF3BFu, 0x8F6Fu, 0x4B00u, 0x4718u};
    extern void pmu_back(void);
    uint32_t k = 0u;

    for (uint32_t i = 0u; i < 6u; i++) {
        code[k++] = k_on[i];
    }
    for (uint32_t i = 0u; i < n; i++) {
        code[k++] = from[i];
    }
    if ((k & 1u) != 0u) {
        code[k++] = 0xBF00u;
    }
    pmu_off = (uint32_t)&code[k];
    for (uint32_t i = 0u; i < 8u; i++) {
        code[k++] = k_off[i];
    }
    code[k++] = (uint16_t)(uint32_t)&pmu_back; /* ldr r3,[pc]; bx r3 */
    code[k++] = (uint16_t)((uint32_t)&pmu_back >> 16);
    barrier();

    pmu_cfsr = 0u;
    for (uint32_t g = 0u; g < 5u; g++) {
        uint32_t v = 0u;

        stopped();
        for (uint32_t i = 0u; i < 8u; i++) {
            EVTYPER(i) = k_events[g][i];
            EVCNTR(i) = 0u;
        }
        CNTENSET = 0xFFu;
        for (uint32_t i = 0u; i < 1024u; i++) {
            buffer[i] = 0u;
        }
        barrier();
        pmu_go(code, &buffer[512], q);
        for (uint32_t i = 0u; i < 8u; i++) {
            const uint32_t c = EVCNTR(i);

            v |= (c > 15u ? 15u : c) << (4u * i);
        }
        say(v);
    }
    say(pmu_cfsr);
}

static void events(void)
{
    static const uint32_t k_zero[4];

    for (uint32_t i = 0u; pmu_questions[i].from != 0; i++) {
        begin(pmu_questions[i].text);
        count(pmu_questions[i].from,
              (uint32_t)(pmu_questions[i].to - pmu_questions[i].from), k_zero);
        end();
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        lanes[i] = (uint32_t)&buffer[256u + 2u * i];
    }
    for (uint32_t i = 0u; i < sizeof(k_words) / sizeof(k_words[0]); i++) {
        const uint16_t w[2] = {(uint16_t)(k_words[i].w >> 16), (uint16_t)k_words[i].w};

        begin("mve");
        say(k_words[i].w);
        count(w, 2u, k_words[i].addresses ? lanes : k_zero);
        end();
    }
}

/* ---- registers ---- */

static void kept(uint32_t at)
{
    begin("kept");
    say(at);
    REG(at) = 0xFFFFFFFFu;
    barrier();
    say(REG(at));
    REG(at) = 0u;
    barrier();
    say(REG(at));
    end();
}

static void fixed(uint32_t at)
{
    begin("fixed");
    say(at);
    say(REG(at));
    end();
}

static void registers(void)
{
    stopped();
    for (uint32_t i = 0u; i < 9u; i++) {
        kept(EVCNTR_AT + 4u * i);
        kept(EVTYPER_AT + 4u * i);
    }
    kept(0xE000307Cu);
    kept(0xE0003E04u);
    fixed(0xE0003E00u);
    for (uint32_t at = 0xE0003FB8u; at < 0xE0004000u; at += 4u) {
        fixed(at);
    }
    fixed(0xE0003CA0u); /* written alone */

    begin("sets"); /* a bit is set in one and cleared in the other */
    for (uint32_t i = 0u; i < 3u; i++) {
        static const uint16_t k_set[3] = {0xC00u, 0xC40u, 0xCC0u};
        static const uint16_t k_clear[3] = {0xC20u, 0xC60u, 0xC80u};
        volatile uint32_t *const set = &REG(0xE0003000u + k_set[i]);
        volatile uint32_t *const clear = &REG(0xE0003000u + k_clear[i]);

        *set = 0xFFFFFFFFu;
        say(*set);
        say(*clear);
        *clear = 0x80000011u;
        say(*set);
        say(*clear);
        *set = 0x00000010u;
        say(*set);
        *clear = 0xFFFFFFFFu;
        say(*clear);
    }
    end();

    begin("bytes"); /* written in parts */
    EVCNTR(0) = 0x1234u;
    REG8(EVCNTR_AT) = 0x56u;
    say(EVCNTR(0));
    EVCNTR(0) = 0x1234u;
    REG8(EVCNTR_AT + 1u) = 0x56u;
    say(EVCNTR(0));
    say(REG8(EVCNTR_AT + 1u));
    EVTYPER(1) = 0x1234u;
    REG16(EVTYPER_AT + 4u) = 0x5678u;
    say(EVTYPER(1));
    say(REG16(EVTYPER_AT + 4u));
    REG(0xE001E300u) = 0x333u; /* and those of its own page */
    REG8(0xE001E301u) = 1u;
    say(REG(0xE001E300u));
    REG16(0xE001E300u) = 0x222u;
    say(REG(0xE001E300u));
    say(REG8(0xE001E301u));
    REG(0xE001E300u) = 0x333u;
    REG(0xE000E00Cu) = 0x00500000u;
    REG8(0xE000E00Cu) = 0u;
    say(REG(0xE000E00Cu));
    REG(0xE000E00Cu) = 0x00400000u;
    say(REG(0xE000E00Cu));
    REG(0xE000E00Cu) = 0u;
    EVTYPER(1) = 0u;
    EVCNTR(0) = 0u;
    end();

    begin("user");
    for (uint32_t i = 0u; i < 5u; i++) {
        static const uint32_t k_at[5] = {EVCNTR_AT, 0xE0003CA0u, 0xE0003E00u,
                                         0xE0005000u, 0xE001E000u};

        pmu_cfsr = 0u;
        say(pmu_user(k_at[i]));
    }
    end();
}

/* ---- what they do ---- */

static void swinc(const char *name, uint32_t ctrl, uint32_t enabled)
{
    static const uint16_t k_start[8] = {0xFFFFu, 5u,      0xFFFFu, 7u,
                                        0xFFFFu, 0xFFFFu, 3u,      0xFFFFu};
    static const uint16_t k_type[8] = {SW_INCR, CHAIN, SW_INCR, SW_INCR,
                                       SW_INCR, CHAIN, CHAIN,   SW_INCR};

    stopped();
    for (uint32_t i = 0u; i < 8u; i++) {
        EVTYPER(i) = k_type[i];
        EVCNTR(i) = k_start[i];
    }
    CNTENSET = enabled;
    CTRL = ctrl;
    barrier();
    begin(name);
    for (uint32_t k = 0u; k < 3u; k++) {
        static const uint32_t k_what[3] = {0x01u, 0xFFFFFFFFu, 0x9Cu};

        SWINC = k_what[k];
        barrier();
        for (uint32_t i = 0u; i < 8u; i += 2u) {
            say(EVCNTR(i) | EVCNTR(i + 1u) << 16);
        }
        say(OVSSET);
    }
    end();
    stopped();
}

static void spin(void)
{
    for (uint32_t i = 0u; i < 200u; i++) {
        __asm__ volatile("nop");
    }
    barrier();
}

/* The cycle counter, which the DWT has as well. */
static void cycles(void)
{
    begin("alias");
    DWT_CTRL = 0u;
    stopped();
    CCNTR = 0x12345678u;
    barrier();
    say(DWT_CYCCNT);
    DWT_CYCCNT = 0x87654321u;
    barrier();
    say(CCNTR);
    CTRL = CTRL_C;
    barrier();
    say(CCNTR);
    say(CTRL);
    end();

    begin("runs"); /* under which of the three enables */
    for (uint32_t i = 0u; i < 8u; i++) {
        DWT_CTRL = i & 1u;
        stopped();
        CNTENSET = (i & 2u) != 0u ? CYCLES : 0u;
        CCNTR = 0u;
        CTRL = (i >> 2) & 1u;
        barrier();
        spin();
        say(DWT_CYCCNT != 0u);
        DWT_CTRL = 0u;
    }
    end();

    begin("wraps");
    for (uint32_t i = 0u; i < 6u; i++) {
        DWT_CTRL = i & 1u;
        stopped();
        CNTENSET = i < 4u ? CYCLES : 0u;
        CCNTR = 0xFFFFFF00u;
        CTRL = CTRL_E | ((i & 2u) != 0u ? CTRL_FZO : 0u);
        barrier();
        spin();
        say(OVSSET);
        say(CCNTR < 0x10000u);
        DWT_CTRL = 0u;
    }
    stopped();
    end();
}

static void behaviour(void)
{
    swinc("swinc", CTRL_E, 0xFFu);
    swinc("swinc-off", 0u, 0xFFu);
    swinc("swinc-some", CTRL_E, 0xA5u);
    swinc("swinc-freeze", CTRL_E | CTRL_FZO, 0xFFu);

    begin("reset"); /* CTRL.P, which leaves the events and what has overflowed */
    stopped();
    for (uint32_t i = 0u; i < 8u; i++) {
        EVTYPER(i) = i;
        EVCNTR(i) = 0x100u + i;
    }
    OVSSET = 0x80000005u;
    CCNTR = 0x55u;
    CTRL = CTRL_P;
    barrier();
    for (uint32_t i = 0u; i < 8u; i++) {
        say(EVCNTR(i) | EVTYPER(i) << 16);
    }
    say(OVSSET);
    say(CCNTR);
    say(CTRL);
    end();

    cycles();

    begin("freeze"); /* with something that has overflowed before */
    for (uint32_t i = 0u; i < 6u; i++) {
        static const uint32_t k_over[3] = {0u, 1u << 5, CYCLES};

        stopped();
        EVTYPER(0) = INST;
        EVTYPER(1) = 0x0011u; /* and cycles, by an event's counter */
        EVTYPER(2) = 0x0007u; /* and something that has to be looked for */
        EVCNTR(0) = 0u;
        EVCNTR(1) = 0u;
        EVCNTR(2) = 0u;
        CCNTR = 0u;
        CNTENSET = CYCLES | 7u;
        OVSSET = k_over[i >> 1];
        CTRL = CTRL_E | ((i & 1u) != 0u ? CTRL_FZO : 0u);
        barrier();
        spin();
        CTRL = 0u;
        barrier();
        say((EVCNTR(0) != 0u) | (EVCNTR(1) != 0u) << 1 | (EVCNTR(2) != 0u) << 2 |
            (CCNTR != 0u) << 3);
    }
    stopped();
    end();

    begin("matches"); /* each comparator's own event */
    stopped();
    for (uint32_t n = 0u; n < (REG(0xE0001000u) >> 28); n++) {
        uint32_t what = 0u;

        DWT_COMP(n) = (uint32_t)&pmu_ret & ~1u;
        DWT_FUNCTION(n) = 2u;
        for (uint32_t i = 0u; i < 8u; i++) {
            EVTYPER(i) = 0x0118u + i;
            EVCNTR(i) = 0u;
        }
        CNTENSET = 0xFFu;
        CTRL = CTRL_E;
        barrier();
        pmu_ret();
        CTRL = 0u;
        barrier();
        for (uint32_t i = 0u; i < 8u; i++) {
            what |= EVCNTR(i) << (4u * i);
        }
        say(what);
        DWT_FUNCTION(n) = 0u;
    }
    end();

    begin("match"); /* a comparator of the pc */
    stopped();
    for (uint32_t n = 0u; n < 2u; n++) {
        DWT_COMP(1) = ((uint32_t)&pmu_ret & ~1u) + 2u * n;
        DWT_FUNCTION(1) = 2u;
        EVTYPER(0) = 0x0119u;
        EVTYPER(1) = 0x0118u;
        EVCNTR(0) = 0u;
        EVCNTR(1) = 0u;
        CNTENSET = 3u;
        CTRL = CTRL_E;
        barrier();
        pmu_ret();
        pmu_ret();
        pmu_ret();
        CTRL = 0u;
        barrier();
        say(EVCNTR(0));
        say(EVCNTR(1));
        DWT_FUNCTION(1) = 0u;
    }
    end();

    begin("match-svc"); /* and of an SVC, which is made as it is taken */
    stopped();
    for (uint32_t n = 0u; n < 2u; n++) {
        DWT_COMP(1) = ((uint32_t)&pmu_svc & ~1u) + 2u * n;
        DWT_FUNCTION(1) = 2u;
        EVTYPER(0) = 0x0119u;
        EVTYPER(1) = INST;
        EVTYPER(2) = 0x0009u;
        EVCNTR(0) = 0u;
        EVCNTR(1) = 0u;
        EVCNTR(2) = 0u;
        CNTENSET = 7u;
        CTRL = CTRL_E;
        barrier();
        pmu_svc();
        pmu_svc();
        CTRL = 0u;
        barrier();
        say(EVCNTR(0));
        say(EVCNTR(2));
        DWT_FUNCTION(1) = 0u;
    }
    end();

    /* And of accesses, which are as many as the bus has; of a value; and of two that
     * make one thing between them. */
    begin("match-data");
    stopped();
    {
        static uint32_t word[8] __attribute__((aligned(32)));
        static const struct {
            uint8_t at[2]; /* in `word`, of two in a row */
            uint16_t f[2];
        } k_f[] = {{{8u, 0u}, {4u | 2u << 10, 0u}},
                   {{8u, 0u}, {5u | 2u << 10, 0u}},
                   {{8u, 0u}, {4u | 3u << 4 | 2u << 10, 0u}},
                   {{4u, 19u}, {4u, 7u}},
                   {{4u, 19u}, {4u, 7u | 3u << 4}},
                   {{8u, 0u}, {4u | 2u << 10, 11u | 2u << 10}},
                   {{8u, 8u}, {4u | 2u << 10, 4u | 2u << 10}}};
        static const uint8_t k_first[] = {2u, 2u, 2u, 2u, 2u, 2u, 2u, 0u, 4u, 6u};

        for (uint32_t j = 0u; j < sizeof(k_first); j++) {
            const uint32_t i = j < 7u ? j : 0u; /* and the others of them, once each */
            const uint32_t n = k_first[j];

            for (uint32_t op = 0u; op < 8u; op++) {
                const uint32_t at = (uint32_t)word;
                const uint32_t v = 0x13579BDFu;
                uint32_t what = 0u;

                for (uint32_t k = 0u; k < 8u; k++) {
                    word[k] = k == 2u ? v : k;
                    EVTYPER(k) = 0x0118u + k;
                    EVCNTR(k) = 0u;
                }
                DWT_COMP(n) = at + k_f[i].at[0];
                DWT_COMP(n + 1u) = (k_f[i].f[1] & 15u) == 11u ? v : at + k_f[i].at[1];
                DWT_FUNCTION(n) = k_f[i].f[0];
                DWT_FUNCTION(n + 1u) = k_f[i].f[1];
                CNTENSET = 0xFFu;
                CTRL = CTRL_E;
                barrier();
                switch (op) {
                case 0u:
                    __asm__ volatile("ldr r3, [%0, #8]" ::"r"(at) : "r3");
                    break;
                case 1u:
                    __asm__ volatile("str %1, [%0, #8]" ::"r"(at), "r"(v) : "memory");
                    break;
                case 2u:
                    __asm__ volatile("ldr r3, [%0, #6]" ::"r"(at) : "r3");
                    break;
                case 3u:
                    __asm__ volatile("ldrd r2, r3, [%0, #4]" ::"r"(at) : "r2", "r3");
                    break;
                case 4u:
                    __asm__ volatile("ldmia %0, {r2, r3, r4, r5, r6, r7}" ::"r"(at)
                                     : "r2", "r3", "r4", "r5", "r6", "r7");
                    break;
                case 5u:
                    __asm__ volatile("strb %1, [%0, #9]" ::"r"(at), "r"(v) : "memory");
                    break;
                case 6u:
                    __asm__ volatile("mov r3, %0\n .inst.w 0xED931F00" ::"r"(at)
                                     : "r3", "s0", "s1", "s2", "s3"); /* vldrw.u32 q0, [r3] */
                    break;
                default:
                    __asm__ volatile("mov r3, %0\n .inst.w 0xED8B0F04" ::"r"(at)
                                     : "r3", "memory"); /* vstrh.32 q0, [r3, #8] */
                    break;
                }
                CTRL = 0u;
                barrier();
                for (uint32_t k = 0u; k < 8u; k++) {
                    what |= EVCNTR(k) << (4u * k);
                }
                say(what);
                DWT_FUNCTION(n) = 0u;
                DWT_FUNCTION(n + 1u) = 0u;
            }
        }
    }
    end();

    begin("match-range"); /* an instruction in a range is one, whatever is said of it */
    stopped();
    for (uint32_t n = 0u; n < 4u; n++) {
        uint32_t what = 0u;

        DWT_COMP(2) = ((uint32_t)&pmu_ret & ~1u) - 4u * (n & 1u);
        DWT_COMP(3) = ((uint32_t)&pmu_ret & ~1u) + 2u * (n >> 1);
        DWT_FUNCTION(2) = 2u;
        DWT_FUNCTION(3) = 3u;
        for (uint32_t i = 0u; i < 8u; i++) {
            EVTYPER(i) = 0x0118u + i;
            EVCNTR(i) = 0u;
        }
        CNTENSET = 0xFFu;
        CTRL = CTRL_E;
        barrier();
        pmu_ret();
        pmu_ret();
        CTRL = 0u;
        barrier();
        for (uint32_t i = 0u; i < 8u; i++) {
            what |= EVCNTR(i) << (4u * i);
        }
        say(what);
        DWT_FUNCTION(3) = 0u;
        DWT_FUNCTION(2) = 0u;
    }
    end();

    begin("trcena"); /* without which there are none of them */
    stopped();
    EVTYPER(0) = INST;
    EVCNTR(0) = 0x111u;
    CNTENSET = 1u;
    DEMCR &= ~TRCENA;
    barrier();
    say(EVCNTR(0));
    say(EVTYPER(0));
    say(REG(0xE0003E00u));
    say(REG(0xE0003FBCu));
    EVCNTR(0) = 0x222u;
    CTRL = CTRL_E;
    barrier();
    spin();
    say(EVCNTR(0) == 0x222u);
    say(CTRL);
    DEMCR |= TRCENA;
    barrier();
    CTRL = 0u;
    barrier();
    say(EVTYPER(0));
    say(CNTENSET);
    say(EVCNTR(0) >= 0x222u);
    end();
}

/* ---- and what else ARMv8.1-M or the Cortex-M55 has beside them ---- */

static void errors(void)
{
    static const uint16_t k_ras[] = {0x000u, 0x008u, 0x01Cu, 0x020u, 0x028u, 0xE04u,
                                     0xFB8u, 0xFBCu, 0xFC8u, 0xFCCu, 0xFD0u, 0xFE0u,
                                     0xFE4u, 0xFE8u, 0xFECu, 0xFF0u, 0xFF4u, 0xFF8u,
                                     0xFFCu};

    REG(0xE0005010u) = 0xFFFFFFFFu; /* nothing is on record */
    barrier();
    fixed(0xE0005010u);
    fixed(0xE0005E00u);
    for (uint32_t i = 0u; i < sizeof(k_ras) / sizeof(k_ras[0]); i++) {
        if (k_ras[i] != 0x01Cu) {
            fixed(0xE0005000u + k_ras[i]);
        }
    }
    kept(0xE0005018u);
    kept(0xE000EF04u);  /* RFSR */
    kept(0xE000E008u);  /* ACTLR */
    kept(0xE000E00Cu);  /* CPPWR */
    kept(0xE000ED3Cu);  /* AFSR */
}

static void implementation(void)
{
    static const uint16_t k_regs[] = {0x018u, 0x100u, 0x104u, 0x110u, 0x120u, 0x124u,
                                      0x12Cu, 0x200u, 0x204u, 0x210u, 0x21Cu, 0x480u,
                                      0x484u, 0x500u, 0x504u, 0x508u, 0x50Cu, 0x600u,
                                      0x700u, 0xFFCu};
    static const uint16_t k_kept[] = {0x000u, 0x004u, 0x010u, 0x014u, 0x300u, 0x304u};

    for (uint32_t i = 0u; i < sizeof(k_regs) / sizeof(k_regs[0]); i++) {
        fixed(0xE001E000u + k_regs[i]);
    }
    for (uint32_t i = 0u; i < sizeof(k_kept) / sizeof(k_kept[0]); i++) {
        const uint32_t was = REG(0xE001E000u + k_kept[i]);

        fixed(0xE001E000u + k_kept[i]);
        if (k_kept[i] == 0x004u || k_kept[i] >= 0x300u) {
            kept(0xE001E000u + k_kept[i]);
            REG(0xE001E000u + k_kept[i]) = was;
        }
    }
}

int main(void)
{
    DEMCR |= TRCENA;
    DWT_CTRL = 0u; /* which a reset leaves as the program before had it */
    CPACR |= 0xFu << 20;
    CCR &= ~(1u << 3); /* UNALIGN_TRP */
    for (uint32_t i = 0u; i < 16u; i++) {
        vectors[i] = (uint32_t)(i <= 6u ? &pmu_fault : &pmu_ret);
    }
    VTOR = (uint32_t)vectors;
    SHCSR |= 7u << 16;
    SHPR3 = 0u;
    barrier();

    registers();
    behaviour();
    errors();
    implementation();
    events();
    put_s("DIFF-END\n");
    diff_stop();
}
