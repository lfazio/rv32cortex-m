/* SPDX-License-Identifier: Apache-2.0 */
/*
 * swo.c - what a Cortex-M7's DWT and ITM say, asked of the part.
 *
 * The program sets the units up itself, but for the pin, and makes one access
 * or one exception at a time with room after it for its packets to leave: the
 * pin is slow and the FIFOs short, and an Overflow packet says how fast the
 * part is and not what it does. run.py --suite swo has the pin's bytes read by
 * the ST-LINK, and the emulator's from its --swo; swo.py makes a line of each
 * test's, from its number on stimulus port 31 to the next one's.
 *
 * What the units answer to a read is printed on the console, as sys.c's tests.
 */
#include "diff.h"

#define REG(a) (*(volatile uint32_t *)(a))
#define REG16(a) (*(volatile uint16_t *)(a))
#define REG8(a) (*(volatile uint8_t *)(a))

#define DEMCR REG(0xE000EDFCu)
#define VTOR REG(0xE000ED08u)
#define ICSR REG(0xE000ED04u)

#define STIM 0xE0000000u
#define ITM_TER REG(0xE0000E00u)
#define ITM_TPR REG(0xE0000E40u)
#define ITM_TCR REG(0xE0000E80u)
#define ITM_LAR REG(0xE0000FB0u)
#define ITM_LSR REG(0xE0000FB4u)

#define DWT_CTRL REG(0xE0001000u)
#define DWT_CYCCNT REG(0xE0001004u)
#define DWT_COMP(n) REG(0xE0001020u + 16u * (n))
#define DWT_MASK(n) REG(0xE0001024u + 16u * (n))
#define DWT_FUNCTION(n) REG(0xE0001028u + 16u * (n))
#define DWT_LAR REG(0xE0001FB0u)
#define DWT_LSR REG(0xE0001FB4u)

#define CYCCNTENA 1u
#define EXCTRCENA (1u << 16)
#define PCSAMPLENA (1u << 12)
#define CYCTAP (1u << 9)

typedef void op_t(uint32_t addr, uint32_t v);
extern char swo_ops[];
extern op_t op_ldr, op_ldrh, op_ldrb, op_str, op_strh, op_strb, op_ldrd, op_strd,
    op_ldm4, op_stm4, op_ldm2, op_ldm3, op_vldr, op_vldrd, op_vstrd, op_ldrex, op_pld,
    op_ldrne, op_svc, op_svc_at, op_user_str, op_user_ldr, op_loop;
extern void swo_handler(void), swo_privileged(void), swo_fault(void), swo_nesting(void),
    swo_loading(void);
extern uint32_t swo_get1(uint32_t addr), swo_get2(uint32_t addr);
extern void swo_put1(uint32_t addr, uint32_t v), swo_put2(uint32_t addr, uint32_t v);
volatile uint32_t swo_faults;

static uint32_t buf[64] __attribute__((aligned(256)));
static uint32_t vectors[32] __attribute__((aligned(128)));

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

static void say(const char *name, uint32_t v)
{
    put_s("t ");
    put_s(name);
    diff_putc(' ');
    put_x(v);
    diff_putc('\n');
}

/*
 * What is left of all ones, and of noughts. Not what was there before: a system
 * reset leaves these units as the last program or the probe had them.
 */
static void bits(const char *name, uint32_t addr)
{
    put_s("t ");
    put_s(name);
    REG(addr) = 0xFFFFFFFFu;
    __asm__ volatile("dsb");
    diff_putc(' ');
    /* But for ITM_TCR's BUSY and DWT_FUNCTION's MATCHED, which are the moment's. */
    put_x(REG(addr) & ~(addr == 0xE0000E80u ? 1u << 23 : addr < 0xE0001028u ? 0u
                                                                           : 1u << 24));
    REG(addr) = 0u;
    __asm__ volatile("dsb");
    diff_putc(' ');
    put_x(REG(addr));
    diff_putc('\n');
}

/* Time for the pin: 60 bytes at 2 MHz, of a core at 16. In registers alone: a
 * count kept on the stack is an access, and a value that is watched. */
static void drain(void)
{
    op_loop(5000u, 0u);
}

static void quiet(void)
{
    for (uint32_t n = 0u; n < 4u; n++) {
        DWT_FUNCTION(n) = 0u;
        (void)DWT_FUNCTION(n); /* and MATCHED with it */
        DWT_MASK(n) = 0u;
        DWT_COMP(n) = 0u;
    }
    DWT_CTRL = CYCCNTENA;
    drain();
}

static void mark(uint32_t test)
{
    quiet();
    REG(STIM + 4u * 31u) = test;
    drain();
}

static void watch(uint32_t n, uint32_t addr, uint32_t mask, uint32_t function)
{
    DWT_COMP(n) = addr;
    DWT_MASK(n) = mask;
    DWT_FUNCTION(n) = function;
    __asm__ volatile("dsb; isb");
}

static void go(op_t *op, uint32_t addr, uint32_t v)
{
    op(addr, v);
    __asm__ volatile("dsb");
    drain();
}

#define AT(n) ((uint32_t)&buf[0] + (n))

static void t_registers(void)
{
    static const uint16_t itm_ids[] = {0xFD0u, 0xFE0u, 0xFE4u, 0xFE8u, 0xFECu, 0xFF0u,
                                       0xFF4u, 0xFF8u, 0xFFCu};

    DWT_CTRL = 0u;
    DWT_CTRL = 0u; /* POSTINIT is not taken while its counter is in use */
    say("dwt-ctrl", DWT_CTRL);
    say("itm-lsr", ITM_LSR);
    say("dwt-lsr", DWT_LSR);
    for (uint32_t i = 0u; i < sizeof(itm_ids) / sizeof(itm_ids[0]); i++) {
        say("itm-id", REG(0xE0000000u + itm_ids[i]));
        say("dwt-id", REG(0xE0001000u + itm_ids[i]));
        say("tpiu-id", REG(0xE0040000u + itm_ids[i]));
    }
    say("tpiu-sspsr", REG(0xE0040000u));
    say("tpiu-ffsr", REG(0xE0040300u));
    say("tpiu-devid", REG(0xE0040FC8u));
    say("tpiu-devtype", REG(0xE0040FCCu));
    bits("dwt-ctrl-w", 0xE0001000u);
    for (uint32_t n = 0u; n < 4u; n++) {
        bits("dwt-comp-w", 0xE0001020u + 16u * n);
        bits("dwt-mask-w", 0xE0001024u + 16u * n);
        bits("dwt-function-w", 0xE0001028u + 16u * n);
    }
    bits("itm-ter-w", 0xE0000E00u);
    bits("itm-tpr-w", 0xE0000E40u);
    bits("itm-tcr-w", 0xE0000E80u);
    ITM_TCR = 0u;
    ITM_TER = 0u;
    say("stim-off", REG(STIM));
    DWT_CTRL = CYCCNTENA;
    DWT_CYCCNT = 0x1000u;
    op_loop(100u, 0u);
    say("cyccnt-moves", DWT_CYCCNT > 0x1000u && DWT_CYCCNT < 0x2000u);
    DWT_CTRL = 0u;
    DWT_CYCCNT = 0x77u;
    __asm__ volatile("nop; nop; nop; nop");
    say("cyccnt-stopped", DWT_CYCCNT);
    for (uint32_t off = 0x08u; off <= 0x18u; off += 4u) {
        bits("dwt-count-w", 0xE0001000u + off);
    }
    say("dwt-hole", REG(0xE0001060u));
    say("itm-hole", REG(0xE0000E04u));

    /* Locked: what is written is not taken, and a stimulus port's is. */
    DWT_LAR = 0u;
    ITM_LAR = 0u;
    __asm__ volatile("dsb");
    say("dwt-lsr-locked", DWT_LSR);
    say("itm-lsr-locked", ITM_LSR);
    DWT_COMP(2) = 0x1234u;
    ITM_TER = 0x5678u;
    __asm__ volatile("dsb");
    say("dwt-locked", DWT_COMP(2));
    say("itm-locked", ITM_TER);
    DWT_LAR = 0xC5ACCE55u;
    ITM_LAR = 0xC5ACCE55u;
    __asm__ volatile("dsb");
    say("dwt-lsr-open", DWT_LSR);

    /* And with TRCENA off. */
    DWT_COMP(2) = 0x1234u;
    ITM_TER = 0x5678u;
    __asm__ volatile("dsb");
    DEMCR &= ~(1u << 24);
    __asm__ volatile("dsb; isb");
    say("demcr-off", DEMCR & 0x01000000u);
    say("dwt-off", DWT_COMP(2));
    say("dwt-ctrl-off", DWT_CTRL);
    say("itm-off", ITM_TER);
    DWT_COMP(2) = 0x4321u;
    ITM_TER = 0x8765u;
    __asm__ volatile("dsb");
    DEMCR |= 1u << 24;
    __asm__ volatile("dsb; isb");
    say("dwt-on-again", DWT_COMP(2));
    say("itm-on-again", ITM_TER);
}

static void t_stimulus(uint32_t *n)
{
    mark(++*n);
    REG(STIM) = 0x44332211u;
    drain();
    REG16(STIM) = 0x6655u;
    drain();
    REG8(STIM) = 0x77u;
    drain();
    REG8(STIM + 4u * 5u) = 0x88u;
    drain();
    mark(++*n); /* a port that is off, and its answer */
    ITM_TER = 0xC0000001u;
    REG(STIM + 4u) = 0x12345678u;
    drain();
    ITM_TER = 0xFFFFFFFFu;
    mark(++*n); /* past the word's first byte */
    REG8(STIM + 1u) = 0x99u;
    drain();
    REG16(STIM + 2u) = 0xAAAAu;
    drain();
}

/* Each operation under one comparator. */
static void each(uint32_t *n, uint32_t cmp, uint32_t mask, uint32_t function)
{
    static op_t *const k_op[] = {op_ldr, op_ldrh, op_ldrb, op_str, op_strh, op_strb};

    mark(++*n);
    watch(cmp, AT(0x10u), mask, function);
    for (uint32_t i = 0u; i < sizeof(k_op) / sizeof(k_op[0]); i++) {
        go(k_op[i], AT(0x10u), 0xC1C2C300u | i);
    }
}

static void t_functions(uint32_t *n)
{
    for (uint32_t f = 0u; f < 16u; f++) {
        if (f >= 4u && f <= 7u) {
            continue; /* a debug event: the probe would have the core */
        }
        each(n, 0u, 0u, f);
        each(n, 0u, 0u, f | 0x20u);
    }
    each(n, 1u, 0u, 3u);
    each(n, 2u, 0u, 3u);
    each(n, 3u, 0u, 3u);
}

/* Which accesses touch what is watched: an address, a size and a mask. */
static void t_touch(uint32_t *n)
{
    static op_t *const k_op[] = {op_ldrb, op_ldrh, op_ldr, op_strb, op_strh, op_str};

    for (uint32_t mask = 0u; mask <= 2u; mask++) {
        for (uint32_t i = 0u; i < sizeof(k_op) / sizeof(k_op[0]); i++) {
            mark(++*n);
            for (uint32_t off = 0u; off < 8u; off++) {
                DWT_FUNCTION(0) = 0u;
                __asm__ volatile("dsb; isb");
                buf[7] = 0x1F1E1D1Cu;
                buf[8] = 0x23222120u;
                buf[9] = 0x27262524u;
                watch(0u, AT(0x20u) + (mask == 0u ? 2u : 0u), mask, 0x22u);
                go(k_op[i], AT(0x1Du + off), 0xD0D1D200u | off);
            }
        }
    }
}

static void t_many(uint32_t *n)
{
    static op_t *const k_op[] = {op_ldrd, op_strd, op_ldm2, op_vldr, op_vldrd, op_vstrd,
                                 op_ldrex, op_pld, op_ldrne};

    for (uint32_t i = 0u; i < sizeof(k_op) / sizeof(k_op[0]); i++) {
        for (uint32_t off = 0u; off < 8u; off += 4u) {
            mark(++*n);
            for (uint32_t w = 0u; w < 64u; w++) {
                buf[w] = 0xB0000000u + w;
            }
            watch(0u, AT(0x40u), 5u, 0x22u); /* 32 bytes: address and value */
            go(k_op[i], AT(0x40u) + off, 0xE1E2E3E4u);
        }
    }
    for (uint32_t f = 1u; f <= 2u; f++) { /* more words, with less said of each */
        for (uint32_t i = 0u; i < 3u; i++) {
            mark(++*n);
            watch(0u, AT(0x40u), 5u, f);
            go(i == 0u ? op_ldm3 : i == 1u ? op_ldm4 : op_stm4, AT(0x40u), 0x33u);
        }
    }
    /* Two or three that match one access. */
    static const uint8_t k_f[][4] = {
        {2u, 1u, 0x21u, 0u}, {1u, 0x21u, 0u, 0u}, {0x21u, 1u, 0u, 0u}, {1u, 1u, 0u, 0u},
        {2u, 2u, 0u, 0u}, {0u, 3u, 2u, 0u}, {0u, 2u, 0u, 3u}, {0u, 0u, 0x22u, 3u},
        {3u, 3u, 3u, 3u}};

    for (uint32_t i = 0u; i < sizeof(k_f) / sizeof(k_f[0]); i++) {
        mark(++*n);
        for (uint32_t c = 0u; c < 4u; c++) {
            watch(c, AT(0x40u), 2u, k_f[i][c]);
        }
        go(op_str, AT(0x40u), 0x01020304u);
    }
    mark(++*n); /* a device */
    watch(0u, 0xE000ED00u, 0u, 3u);
    go(op_ldr, 0xE000ED00u, 0u);
}

/* DWT_FUNCTION's MATCHED, which a read takes away, for each function. */
static void t_matched(uint32_t *n)
{
    mark(++*n);
    for (uint32_t f = 1u; f < 16u; f++) {
        if (f >= 4u && f <= 7u) {
            continue;
        }
        say("matched", f);
        watch(1u, f == 8u ? (uint32_t)op_ldr & ~1u : AT(0x10u), 0u, f);
        (void)DWT_FUNCTION(1);
        go(op_ldr, AT(0x10u), 0u);
        say("matched-read", DWT_FUNCTION(1));
        say("matched-again", DWT_FUNCTION(1));
        go(op_str, AT(0x10u), 0u);
        say("matched-write", DWT_FUNCTION(1));
        go(op_str, AT(0x14u), 0u);
        say("matched-other", DWT_FUNCTION(1));
    }
}

/* A value watched, alone and at an address of comparator 0's. */
static void t_values(uint32_t *n)
{
    static const uint32_t k_f[] = {
        0x10Bu | 2u << 10, 0x102u | 2u << 10, 0x10Cu | 2u << 10, 0x10Du | 2u << 10,
        0x10Bu | 1u << 10, 0x10Bu | 0u << 10, 0x109u, 0x10Au};

    for (uint32_t i = 0u; i < sizeof(k_f) / sizeof(k_f[0]); i++) {
        mark(++*n);
        DWT_COMP(1) = 0x5A5A5A5Au;
        DWT_FUNCTION(1) = k_f[i] | 1u << 12 | 1u << 16; /* DATAVADDR0,1: itself */
        say("function1", DWT_FUNCTION(1));
        static const struct {
            op_t *op;
            uint32_t v;
        } k_do[] = {{op_str, 0x5A5A5A5Au}, {op_ldr, 0u}, {op_strh, 0x5A5Au},
                    {op_strb, 0x5Au}, {op_str, 0x005A5A00u}, {op_str, 0x5A000000u},
                    {op_str, 0x5B5B5B5Bu}};

        for (uint32_t k = 0u; k < sizeof(k_do) / sizeof(k_do[0]); k++) {
            (void)DWT_FUNCTION(1);
            go(k_do[k].op, AT(0x60u), k_do[k].v);
            say("value", DWT_FUNCTION(1));
        }
    }
    /* Linked to an address of comparator 0's, or to either of two. */
    for (uint32_t i = 0u; i < 3u; i++) {
        quiet();
        DWT_COMP(0) = AT(0x60u);
        DWT_COMP(2) = AT(0x68u);
        DWT_COMP(1) = 0x5A5A5A5Au;
        DWT_FUNCTION(1) = 0x90Bu | (i == 1u ? 2u << 16 : 0u) | (i == 2u ? 1u << 16 : 0u);
        for (uint32_t off = 0x60u; off <= 0x68u; off += 4u) {
            (void)DWT_FUNCTION(1);
            go(op_str, AT(off), 0x5A5A5A5Au);
            say("linked", DWT_FUNCTION(1));
        }
        say("linked-0", DWT_FUNCTION(0));
        say("linked-2", DWT_FUNCTION(2));
    }
}

static void t_exceptions(uint32_t *n)
{
    for (uint32_t i = 0u; i < 32u; i++) {
        vectors[i] = (uint32_t)swo_handler | 1u;
    }
    __asm__ volatile("mrs %0, msp" : "=r"(vectors[0]));
    const uint32_t was = VTOR;

    VTOR = (uint32_t)vectors;
    __asm__ volatile("dsb; isb");
    mark(++*n);
    DWT_CTRL = CYCCNTENA | EXCTRCENA;
    go(op_svc, 0u, 0u);
    mark(++*n);
    DWT_CTRL = CYCCNTENA | EXCTRCENA;
    ICSR = 1u << 28; /* PendSV */
    __asm__ volatile("dsb; isb");
    drain();
    mark(++*n); /* one after the other */
    DWT_CTRL = CYCCNTENA | EXCTRCENA;
    ICSR = 1u << 28 | 1u << 26; /* and SysTick */
    __asm__ volatile("dsb; isb");
    drain();
    mark(++*n); /* off again */
    go(op_svc, 0u, 0u);
    mark(++*n); /* what is read of the vectors */
    watch(0u, (uint32_t)vectors, 7u, 0x22u);
    go(op_svc, 0u, 0u);
    for (uint32_t w = 0u; w < 8u; w++) { /* a word of what an entry stores */
        mark(++*n);
        watch(0u, AT(0x80u) + 4u * w, 0u, w == 0u ? 3u : 0x21u);
        go(op_svc_at, AT(0xA0u), 0x33u);
    }
    vectors[14] = (uint32_t)swo_nesting | 1u;
    mark(++*n); /* one inside the other */
    DWT_CTRL = CYCCNTENA | EXCTRCENA;
    ICSR = 1u << 28;
    __asm__ volatile("dsb; isb");
    drain();

    /* A user's: the ports the privilege register leaves them, and the rest. */
    vectors[3] = (uint32_t)swo_fault | 1u;
    vectors[11] = (uint32_t)swo_privileged | 1u;
    mark(++*n);
    ITM_TPR = 2u;
    go(op_user_str, STIM + 4u * 7u, 0x71u);
    say("user-stim-7", swo_faults);
    go(op_user_str, STIM + 4u * 8u, 0x81u);
    say("user-stim-8", swo_faults);
    go(op_user_ldr, STIM + 4u * 8u, 0u);
    say("user-stim-read", swo_faults);
    go(op_user_str, 0xE0000E00u, 0u);
    say("user-ter", swo_faults);
    say("user-ter-is", ITM_TER);
    ITM_TER = 0xFFFFFFFFu;
    go(op_user_str, 0xE0000E40u, 0u);
    say("user-tpr", swo_faults);
    say("user-tpr-is", ITM_TPR);
    ITM_TPR = 0u;
    go(op_user_str, 0xE0000E80u, 0u);
    say("user-tcr", swo_faults);
    say("user-tcr-is", ITM_TCR & 0x7FFFFFu);
    go(op_user_ldr, 0xE0000E80u, 0u);
    say("user-tcr-read", swo_faults);
    go(op_user_ldr, 0xE0001000u, 0u);
    say("user-dwt-read", swo_faults);
    go(op_user_str, 0xE0001020u, 0x55u);
    say("user-dwt", swo_faults);
    say("user-dwt-is", DWT_COMP(0));
    go(op_user_ldr, 0xE0040000u, 0u);
    say("user-tpiu-read", swo_faults);
    VTOR = was;
    __asm__ volatile("dsb; isb");
}

static void t_samples(uint32_t *n)
{
    static const struct {
        uint16_t ctrl;
        uint16_t init;
        uint32_t turns;
    } k_s[] = {{CYCTAP | 3u << 1, 0u, 20000u},   /* each 4,096 periods */
               {CYCTAP | 0u << 1, 0u, 20000u},   /* each 1,024 */
               {CYCTAP | 1u << 1, 7u, 20000u},   /* each 2,048, after 8,192 */
               {0u | 15u << 1, 0u, 5000u}};      /* each 1,024, by the other tap */

    for (uint32_t i = 0u; i < sizeof(k_s) / sizeof(k_s[0]); i++) {
        for (uint32_t ev = 0u; ev < 2u; ev++) {
            mark(++*n);
            DWT_CTRL = k_s[i].ctrl | (uint32_t)k_s[i].init << 5;
            DWT_CYCCNT = 0u;
            DWT_CTRL |= ev == 0u ? PCSAMPLENA : 1u << 22;
            DWT_CTRL |= CYCCNTENA;
            op_loop(k_s[i].turns, 0u);
            DWT_CTRL &= ~CYCCNTENA; /* and how long that was */
            const uint32_t took = DWT_CYCCNT;

            DWT_CTRL = CYCCNTENA;
            drain();
            /* and so how many there should have been */
            const uint32_t t = took >> ((k_s[i].ctrl & CYCTAP) != 0u ? 10 : 6);
            const uint32_t each = ((k_s[i].ctrl >> 1) & 15u) + 1u;

            REG(STIM + 4u * 29u) =
                t <= k_s[i].init ? 0u : (t - k_s[i].init - 1u) / each + 1u;
            drain();
        }
    }
    for (uint32_t f = 1u; f < 16u; f++) { /* at a time, by comparator 0 */
        if (f >= 4u && f <= 7u) {
            continue;
        }
        mark(++*n);
        DWT_CYCCNT = 0u;
        watch(0u, 5000u, 0u, 0x80u | f);
        op_loop(5000u, 0u);
        drain();
        say("cycle", f);
        say("cycle-matched", DWT_FUNCTION(0));
    }

    /* Asleep, until SysTick. */
    for (uint32_t i = 0u; i < 32u; i++) {
        vectors[i] = (uint32_t)swo_handler | 1u;
    }
    const uint32_t was = VTOR;

    VTOR = (uint32_t)vectors;
    __asm__ volatile("dsb; isb");
    mark(++*n);
    REG(0xE000E014u) = 40000u;
    REG(0xE000E018u) = 0u;
    DWT_CTRL = CYCTAP | 1u << 1;
    DWT_CYCCNT = 0u;
    REG(0xE000E010u) = 7u;
    DWT_CTRL |= PCSAMPLENA;
    DWT_CTRL |= CYCCNTENA;
    __asm__ volatile("dsb; wfi");
    REG(0xE000E010u) = 0u;
    DWT_CTRL &= ~CYCCNTENA;
    const uint32_t slept = DWT_CYCCNT;

    say("slept", slept > 30000u && slept < 50000u);
    DWT_CTRL = CYCCNTENA;
    drain();
    REG(STIM + 4u * 29u) = ((slept >> 10) - 1u) / 2u + 1u;
    drain();
    VTOR = was;
    __asm__ volatile("dsb; isb");
}

/* What each of the switches keeps back. */
static void t_switches(uint32_t *n)
{
    static const struct {
        uint32_t tcr, ctrl;
    } k_w[] = {{1u << 16 | 1u, CYCCNTENA | EXCTRCENA},      /* TXENA off */
               {1u << 16 | 1u << 3, CYCCNTENA | EXCTRCENA}, /* ITMENA off */
               {1u << 16 | 1u << 3 | 1u, EXCTRCENA},        /* no counter */
               {1u << 3 | 1u, CYCCNTENA | EXCTRCENA}};      /* an ID of 0 */

    for (uint32_t i = 0u; i < 32u; i++) {
        vectors[i] = (uint32_t)swo_handler | 1u;
    }
    const uint32_t was = VTOR;

    VTOR = (uint32_t)vectors;
    __asm__ volatile("dsb; isb");
    for (uint32_t i = 0u; i < sizeof(k_w) / sizeof(k_w[0]); i++) {
        mark(++*n);
        ITM_TCR = k_w[i].tcr;
        DWT_CTRL = k_w[i].ctrl;
        watch(0u, AT(0x10u), 0u, 3u);
        for (uint32_t k = 0u; k < 12u; k++) { /* more than would be held back */
            go(op_str, AT(0x10u), k);
        }
        say("switch-matched", DWT_FUNCTION(0));
        go(op_svc, 0u, 0u);
        REG8(STIM) = 9u;
        drain();
        ITM_TCR = 1u << 16 | 1u << 3 | 1u;
    }
    mark(++*n); /* TRCENA */
    DEMCR &= ~(1u << 24);
    __asm__ volatile("dsb; isb");
    REG8(STIM) = 9u;
    drain();
    DEMCR |= 1u << 24;
    __asm__ volatile("dsb; isb");
    VTOR = was;
    __asm__ volatile("dsb; isb");
}

static void t_times(uint32_t *n)
{
    mark(++*n);
    ITM_TCR = 1u << 16 | 1u << 3 | 1u << 1 | 1u; /* TSENA */
    drain();
    REG8(STIM) = 1u;
    drain();
    REG8(STIM) = 2u;
    drain();
    watch(0u, AT(0x10u), 0u, 3u);
    go(op_str, AT(0x10u), 0x99u);
    ITM_TCR = 1u << 16 | 1u << 3 | 1u;
    mark(++*n); /* a long time with nothing to say */
    REG8(STIM) = 4u;
    drain();
    ITM_TCR = 1u << 16 | 1u << 3 | 1u << 1 | 1u;
    drain();
    REG8(STIM) = 5u;
    op_loop(1100000u, 0u);
    REG8(STIM) = 6u;
    drain();
    ITM_TCR = 1u << 16 | 1u << 3 | 1u;
    mark(++*n); /* a synchronization, as the counter's bit 24 turns */
    ITM_TCR = 1u << 16 | 1u << 3 | 1u << 2 | 1u; /* SYNCENA */
    DWT_CTRL = CYCCNTENA | 1u << 10;
    DWT_CYCCNT = 0x00FFFFC0u;
    drain();
    REG8(STIM) = 3u;
    drain();
    ITM_TCR = 1u << 16 | 1u << 3 | 1u;
}

static uint32_t all_vectors(void (*handler)(void))
{
    const uint32_t was = VTOR;

    for (uint32_t i = 0u; i < 32u; i++) {
        vectors[i] = (uint32_t)handler | 1u;
    }
    VTOR = (uint32_t)vectors;
    __asm__ volatile("dsb; isb");
    return was;
}

/* A handler's own accesses and pcs, from its first instruction on. */
static void t_handlers(uint32_t *n)
{
    const uint32_t was = all_vectors(swo_loading);

    for (uint32_t i = 0u; i < 4u; i++) { /* a pc, by comparator 1 */
        quiet();
        watch(1u, ((uint32_t)swo_loading & ~1u) + 2u * i, 0u, 8u);
        go(op_svc, AT(0x10u), 0x44u);
        say("handler-pc", DWT_FUNCTION(1));
    }
    for (uint32_t f = 1u; f <= 3u; f++) {
        mark(++*n);
        watch(0u, AT(0x10u), 0u, f);
        go(op_svc, AT(0x10u), 0x45u);
    }
    mark(++*n); /* the table that the entry has just read */
    vectors[16] = 0x12345678u;
    watch(0u, (uint32_t)vectors, 7u, 0x22u);
    go(op_svc, (uint32_t)&vectors[16], 0x9ABCDEF0u);
    for (uint32_t w = 0u; w < 4u; w++) { /* a frame's words beside the exception's */
        static const uint8_t k_f[] = {2u, 1u, 0x21u};

        if (w == 2u) {
            continue; /* r12 and lr, which are the image's */
        }
        for (uint32_t f = 0u; f < sizeof(k_f) / sizeof(k_f[0]); f++) {
            mark(++*n);
            DWT_CTRL = CYCCNTENA | EXCTRCENA;
            watch(0u, AT(0x80u) + 8u * w, 3u, k_f[f]);
            go(op_svc_at, AT(0xA0u), 0x46u);
        }
    }
    mark(++*n); /* the exceptions first, and then those who may say them */
    ITM_TCR = 1u << 16 | 1u;
    DWT_CTRL = CYCCNTENA | EXCTRCENA;
    ITM_TCR = 1u << 16 | 1u << 3 | 1u;
    go(op_svc, AT(0x10u), 0x47u);

    /* Which pcs a comparator has: bit 0, and a mask. */
    static const struct {
        int8_t off;
        uint8_t mask;
    } k_pc[] = {{0, 0u}, {1, 0u}, {2, 0u}, {4, 0u}, {2, 1u}, {2, 2u}, {6, 2u}, {6, 3u},
                {8, 3u}, {5, 3u}, {12, 4u}, {0, 1u}, {0, 2u}, {0, 3u}, {0, 4u}, {-8, 4u},
                {-8, 3u}, {-7, 4u}, {-4, 4u}, {-8, 5u}, {-8, 31u}};

    say("op-ldrb", (uint32_t)op_ldrb & 31u); /* 8 past a multiple of 16 */
    for (uint32_t i = 0u; i < sizeof(k_pc) / sizeof(k_pc[0]); i++) {
        quiet();
        watch(1u, ((uint32_t)op_ldrb & ~1u) + (uint32_t)k_pc[i].off, k_pc[i].mask, 8u);
        go(op_ldrb, AT(0x10u), 0u);
        say("pc-masked", DWT_FUNCTION(1));
    }
    /* And of an address, with bits set that the mask takes away. */
    for (uint32_t mask = 0u; mask <= 4u; mask++) {
        for (uint32_t off = 0u; off < 8u; off++) {
            static op_t *const k_op[] = {op_strb, op_strh, op_str};

            for (uint32_t i = 0u; i < 3u; i++) {
                uint32_t had = 0u;

                quiet();
                watch(1u, AT(0x20u) + off, mask, 0x0Au);
                for (uint32_t at = 0u; at < 16u; at += 1u << i) {
                    (void)DWT_FUNCTION(1);
                    k_op[i](AT(0x20u) + at, 0u);
                    __asm__ volatile("dsb");
                    had |= (DWT_FUNCTION(1) >> 24 & 1u) << at;
                }
                say("address-masked", had);
            }
        }
    }
    VTOR = was;
    __asm__ volatile("dsb; isb");
}

/* An access across two words, from each place in one, and who has the next word;
 * and one instruction that a comparator has the pc of, and another an address. */
static void t_across(uint32_t *n)
{
    static op_t *const k_op[] = {op_str, op_strh, op_ldr, op_ldrh};

    for (uint32_t i = 0u; i < sizeof(k_op) / sizeof(k_op[0]); i++) {
        for (uint32_t off = 0u; off < 12u; off++) {
            quiet();
            watch(1u, AT(0x20u), 2u, 11u);
            watch(2u, AT(0x24u), 2u, 11u);
            watch(3u, AT(0x28u), 2u, 11u);
            go(k_op[i], AT(0x20u + off), 0u);
            say("across", (DWT_FUNCTION(1) >> 24 & 1u) | (DWT_FUNCTION(2) >> 23 & 2u) |
                              (DWT_FUNCTION(3) >> 22 & 4u));
        }
    }
    static const uint8_t k_f[][2] = {{1u, 0x21u}, {0x21u, 1u}, {3u, 0x21u}, {0x21u, 3u},
                                     {2u, 1u}, {1u, 2u}, {2u, 0x21u}, {0x21u, 2u},
                                     {0x22u, 1u}, {1u, 0x22u}};

    for (uint32_t i = 0u; i < sizeof(k_f) / sizeof(k_f[0]); i++) {
        for (uint32_t k = 0u; k < 2u; k++) {
            mark(++*n);
            buf[16] = 0x10101010u;
            buf[17] = 0x20202020u;
            watch(0u, AT(0x40u), 2u, k_f[i][0]);
            watch(1u, AT(0x44u), 2u, k_f[i][1]);
            go(k == 0u ? op_ldm2 : op_strd, AT(0x40u), 0x30303030u);
        }
    }
}

static void t_more_values(void)
{
    static const uint32_t k_v[] = {0x00000011u, 0x00001100u, 0x11000000u, 0x00000111u,
                                   0x00001111u, 0x11110000u, 0x00111100u, 0x01111110u,
                                   0x11111111u, 0x91111111u};

    for (uint32_t wide = 0u; wide < 3u; wide++) {
        quiet();
        DWT_COMP(1) = 0x11111111u;
        DWT_FUNCTION(1) = 0x10Bu | wide << 10 | 1u << 12 | 1u << 16;
        for (uint32_t i = 0u; i < sizeof(k_v) / sizeof(k_v[0]); i++) {
            (void)DWT_FUNCTION(1);
            go(op_str, AT(0x60u), k_v[i]);
            say("value-of", DWT_FUNCTION(1));
        }
    }
    for (uint32_t link = 0u; link < 16u; link++) {
        quiet();
        DWT_COMP(0) = AT(0x60u);
        DWT_COMP(2) = AT(0x68u);
        DWT_COMP(3) = AT(0x6Cu);
        DWT_COMP(1) = 0x5A5A5A5Au;
        DWT_FUNCTION(1) = 0x90Bu | (link & 3u) << 12 | (link >> 2) << 16;
        for (uint32_t off = 0x60u; off <= 0x6Cu; off += 4u) {
            (void)DWT_FUNCTION(1);
            go(op_str, AT(off), 0x5A5A5A5Au);
            say("link", DWT_FUNCTION(1));
        }
    }
}

/* A register's bytes and halfwords, read and written. */
static void parts(const char *name, uint32_t addr)
{
    REG(addr) = 0x1122B344u;
    __asm__ volatile("dsb");
    for (uint32_t i = 0u; i < 4u; i++) {
        say(name, swo_get1(addr + i));
    }
    say(name, swo_get2(addr));
    say(name, swo_get2(addr + 2u));
    swo_put1(addr + 1u, 0xA5u);
    say(name, REG(addr));
    swo_put2(addr + 2u, 0xC6D7u);
    say(name, REG(addr));
    say(name, swo_faults);
}

static void t_fields(uint32_t *n)
{
    static const uint16_t k_ids[] = {0xFD4u, 0xFD8u, 0xFDCu};
    const uint32_t was = all_vectors(swo_fault);

    quiet();
    for (uint32_t i = 0u; i < sizeof(k_ids) / sizeof(k_ids[0]); i++) {
        say("itm-id-more", REG(0xE0000000u + k_ids[i]));
        say("dwt-id-more", REG(0xE0001000u + k_ids[i]));
        say("tpiu-id-more", REG(0xE0040000u + k_ids[i]));
    }
    DWT_COMP(0) = 0x76543210u;
    REG(0xE000101Cu) = 0x55u; /* PCSR, which is not to be written */
    __asm__ volatile("dsb");
    say("comp0-beside-pcsr", DWT_COMP(0));
    say("dwt-hole-in", REG(0xE000102Cu));
    say("itm-hole-low", REG(0xE0000080u));
    REG(0xE000102Cu) = 0xFFFFFFFFu;
    __asm__ volatile("dsb");
    say("dwt-hole-in", REG(0xE000102Cu));
    swo_faults = 0u;
    parts("dwt-parts", 0xE0001020u);
    parts("dwt-parts-3", 0xE0001050u);
    quiet();
    mark(++*n);
    parts("itm-parts", 0xE0000E00u);
    ITM_TER = 0xFFFFFFFFu;

    /* The groups of ports that a user may open and close. */
    vectors[11] = (uint32_t)swo_privileged | 1u;
    __asm__ volatile("dsb");
    for (uint32_t t = 0u; t < 16u; t += 1u) {
        ITM_TPR = t;
        ITM_TER = 0xFFFFFFFFu;
        go(op_user_str, 0xE0000E00u, 0x24242424u);
        say("user-ter-of", ITM_TER);
    }
    ITM_TPR = 0u;
    ITM_TER = 0xFFFFFFFFu;
    VTOR = was;
    __asm__ volatile("dsb; isb");
}

/* The TPIU's own, when nobody listens any longer. */
static void t_tpiu(void)
{
    static const struct {
        const char *name;
        uint16_t r;
    } k[] = {{"tpiu-cspsr-w", 0x004u}, {"tpiu-acpr-w", 0x010u}, {"tpiu-sppr-w", 0x0F0u},
             {"tpiu-ffcr-w", 0x304u}, {"tpiu-itctrl-w", 0xF00u}};
    const uint32_t was = all_vectors(swo_fault);

    vectors[11] = (uint32_t)swo_privileged | 1u;
    __asm__ volatile("dsb");
    swo_faults = 0u;
    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const uint32_t addr = 0xE0040000u + k[i].r;
        const uint32_t kept = REG(addr);

        for (uint32_t v = 0u; v < 34u; v++) {
            REG(addr) = v < 32u ? 1u << v : v == 32u ? 0xFFFFFFFFu : 0u;
            __asm__ volatile("dsb");
            if (v < 5u || v > 31u || REG(addr) != 0u) {
                say(k[i].name, REG(addr));
            }
        }
        if (k[i].r == 0x010u) {
            parts("tpiu-parts", addr);
        }
        REG(addr) = kept;
        __asm__ volatile("dsb");
    }
    REG(0xE0040FA0u) = 0xFFFFFFFFu;
    __asm__ volatile("dsb");
    say("tpiu-claimset", REG(0xE0040FA0u));
    say("tpiu-claimclr", REG(0xE0040FA4u));
    REG(0xE0040FA4u) = 5u;
    __asm__ volatile("dsb");
    say("tpiu-claimset", REG(0xE0040FA0u));
    say("tpiu-claimclr", REG(0xE0040FA4u));
    REG(0xE0040FA0u) = 1u;
    __asm__ volatile("dsb");
    say("tpiu-claimclr", REG(0xE0040FA4u));
    REG(0xE0040FA4u) = 0xFu;
    __asm__ volatile("dsb");
    say("tpiu-claimclr", REG(0xE0040FA4u));
    say("tpiu-lsr", REG(0xE0040FB4u));
    say("tpiu-hole", REG(0xE0040008u));
    say("tpiu-faults", swo_faults);
    const uint32_t kept = REG(0xE0040010u);

    REG(0xE0040010u) = 0x123u;
    __asm__ volatile("dsb");
    go(op_user_str, 0xE0040010u, 0x77u);
    say("user-tpiu", swo_faults);
    say("user-tpiu-is", REG(0xE0040010u));
    DEMCR &= ~(1u << 24); /* and without TRCENA */
    __asm__ volatile("dsb; isb");
    say("tpiu-off", REG(0xE0040010u));
    REG(0xE0040010u) = 0x99u;
    __asm__ volatile("dsb");
    say("tpiu-off", REG(0xE0040010u));
    DEMCR |= 1u << 24;
    __asm__ volatile("dsb; isb");
    say("tpiu-on-again", REG(0xE0040010u));
    REG(0xE0040010u) = kept;
    VTOR = was;
    __asm__ volatile("dsb; isb");
}

int main(void)
{
    uint32_t n = 0u;

    put_s("DIFF-BEGIN\n");
    DEMCR |= 1u << 24; /* TRCENA */
    __asm__ volatile("dsb; isb");
    ITM_LAR = 0xC5ACCE55u;
    DWT_LAR = 0xC5ACCE55u;
    t_registers();
    ITM_LAR = 0xC5ACCE55u;
    DWT_LAR = 0xC5ACCE55u;

    quiet();
    ITM_TER = 0xFFFFFFFFu;
    ITM_TPR = 0u;
    ITM_TCR = 1u << 16 | 1u << 3 | 1u; /* an ID, the DWT's too, and on */
    say("itm-tcr", ITM_TCR);
    say("stim-on", REG(STIM));
    REG(STIM + 4u * 30u) = (uint32_t)swo_ops;
    drain();
    REG(STIM + 4u * 30u) = (uint32_t)buf;
    drain();
    REG(STIM + 4u * 30u) = (uint32_t)vectors;
    drain();
    REG(STIM + 4u * 30u) = (uint32_t)op_loop & ~1u;
    drain();

    t_stimulus(&n);
    t_functions(&n);
    t_touch(&n);
    t_many(&n);
    t_values(&n);
    t_matched(&n);
    t_exceptions(&n);
    t_samples(&n);
    t_times(&n);
    t_switches(&n);
    t_handlers(&n);
    t_more_values();
    t_across(&n);
    t_fields(&n);
    mark(0xFFFFu);
    drain();
    t_tpiu();
    say("tests", n);
    put_s("DIFF-END\n");
    diff_stop();
    return 0;
}
