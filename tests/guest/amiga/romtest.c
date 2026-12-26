/* SPDX-License-Identifier: Apache-2.0 */
/*
 * romtest.c - a ROM for an Amiga, whose program asks the machine what the
 * Amiga Hardware Reference Manual says of it and prints each answer on the
 * serial port. tests/guest/amiga/romtest.py runs it on both backends, makes
 * the disk that it reads and looks at the one that it leaves.
 *
 * Nothing in it is Commodore's: it starts from the processor's reset.
 */
#include <stdbool.h>
#include <stdint.h>

#define CUSTOM(r) (*(volatile uint16_t *)(0xDFF000u + (r)))
#define CIA_A(r) (*(volatile uint8_t *)(0xBFE001u + 0x100u * (r)))
#define CIA_B(r) (*(volatile uint8_t *)(0xBFD000u + 0x100u * (r)))

enum { PRA, PRB, DDRA, DDRB, TALO, TAHI, TBLO, TBHI, TODLO, TODMID, TODHI,
       SDR = 12, ICR, CRA, CRB };

#define DMACONR CUSTOM(0x002)
#define VPOSR CUSTOM(0x004)
#define VHPOSR CUSTOM(0x006)
#define CLXDAT CUSTOM(0x00E)
#define ADKCONR CUSTOM(0x010)
#define SERDATR CUSTOM(0x018)
#define INTENAR CUSTOM(0x01C)
#define INTREQR CUSTOM(0x01E)
#define SERDAT CUSTOM(0x030)
#define SERPER CUSTOM(0x032)
#define DMACON CUSTOM(0x096)
#define INTENA CUSTOM(0x09A)
#define INTREQ CUSTOM(0x09C)
#define ADKCON CUSTOM(0x09E)

extern void (*volatile vectors[256])(void);
extern void level1(void), level2(void), level3(void), level4(void), level5(void),
    level6(void), level7(void);
uint32_t do_reset(void);
uint32_t spin(uint32_t n);
extern const uint8_t spin_end[];

static void set_long(uint32_t r, uint32_t v)
{
    CUSTOM(r) = (uint16_t)(v >> 16);
    CUSTOM(r + 2) = (uint16_t)v;
}

/* ------------------------------------------------------------------ */
/* What is printed                                                     */
/* ------------------------------------------------------------------ */

static void putch(char ch)
{
    while ((SERDATR & 0x2000u) == 0u) {
    }
    SERDAT = (uint16_t)(0x100u | (uint8_t)ch);
}

static void print(const char *s)
{
    while (*s != '\0') {
        putch(*s++);
    }
}

static void sent(void) /* and out of the transmitter, which interrupts */
{
    while ((SERDATR & 0x1000u) == 0u) {
    }
}

static void number(uint32_t v)
{
    char d[10];
    uint32_t n = 0u;

    do {
        d[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0u);
    while (n != 0u) {
        putch(d[--n]);
    }
}

static void hex(uint32_t v)
{
    print("0x");
    for (int i = 28; i >= 0; i -= 4) {
        putch("0123456789abcdef"[(v >> i) & 15u]);
    }
}

void unexpected(uint32_t vector, uint32_t sr, uint32_t pc)
{
    print("\nUNEXPECTED TRAP vector ");
    number(vector);
    print(" sr ");
    hex(sr);
    print(" pc ");
    hex(pc);
    putch('\n');
}

static uint32_t g_failed;

static void check(const char *what, uint32_t got, uint32_t want)
{
    if (got == want) {
        print("  ok ");
        print(what);
    } else {
        g_failed++;
        print("  FAIL ");
        print(what);
        print(": ");
        hex(got);
        print(", not ");
        hex(want);
    }
    putch('\n');
}

/* A figure with some room either way; it is printed, for the two backends'
 * to be compared. */
static void about(const char *what, uint32_t got, uint32_t from, uint32_t to)
{
    print((got >= from && got <= to) ? "  ok " : "  FAIL ");
    g_failed += (got >= from && got <= to) ? 0u : 1u;
    print(what);
    print(": ");
    number(got);
    putch('\n');
}

static uint32_t g_seed = 2463534242u;

static uint32_t next(void) /* Marsaglia's, as romtest.py has it */
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed;
}

/* And one that depends on the model: romtest.py has what each should say. */
static void says(const char *what, uint32_t v)
{
    print("  is ");
    print(what);
    print(": ");
    number(v);
    putch('\n');
}

/* ------------------------------------------------------------------ */
/* Interrupts                                                          */
/* ------------------------------------------------------------------ */

static volatile uint32_t g_taken[8];  /* of each level */
static volatile uint16_t g_beam[8];   /* where the beam was at the last */
static volatile uint8_t g_icr[2];     /* what the CIAs said */
static volatile uint8_t g_key[16];
static volatile uint32_t g_keys;
static volatile bool g_listen; /* to the keyboard, which is answered then */

static uint32_t status(void)
{
    uint16_t v;

    __asm__ volatile("move.w %%sr, %0" : "=d"(v));
    return v;
}

static void mask(uint16_t level)
{
    const uint16_t v = (uint16_t)(0x2000u | level << 8);

    __asm__ volatile("move.w %0, %%sr" : : "d"(v) : "cc", "memory");
}

static void took(uint32_t level, uint16_t bits)
{
    g_beam[level] = VHPOSR;
    g_taken[(status() >> 8 & 7u) == level ? level : 0u]++;
    INTREQ = bits;
}

void level1_c(void) { took(1u, 0x0007u); }
void level3_c(void) { took(3u, 0x0070u); }
void level4_c(void) { took(4u, 0x0780u); }
void level5_c(void) { took(5u, 0x1800u); }

void level2_c(void)
{
    const uint8_t why = CIA_A(ICR);

    g_icr[0] |= why;
    if (g_listen && (why & 8u) != 0u) { /* a byte of the keyboard's */
        const uint8_t v = (uint8_t)~CIA_A(SDR);
        const uint8_t from = CIA_B(TODLO);

        g_key[g_keys++ & 15u] = (uint8_t)(v >> 1 | v << 7);
        CIA_A(CRA) = 0x40u; /* the line low, for 85 us and more */
        while ((uint8_t)(CIA_B(TODLO) - from) < 3u) {
        }
        CIA_A(CRA) = 0u;
    }
    took(2u, 0x0008u);
}

void level6_c(void)
{
    g_icr[1] |= CIA_B(ICR);
    took(6u, 0x6000u);
}

void level7_c(void) { took(7u, 0u); }

static void test_interrupts(void)
{
    static const uint8_t k_level[14] = {1, 1, 1, 2, 3, 3, 3, 4, 4, 4, 4, 5, 5, 6};
    static uint32_t good, held, others;

    sent();
    for (uint32_t i = 0u; i < 14u; i++) {
        const uint32_t level = k_level[i];
        uint32_t before = 0u;

        INTREQ = 0x7FFFu;
        mask((uint16_t)level);
        INTENA = (uint16_t)(0xC000u | 1u << i);
        INTREQ = (uint16_t)(0x8000u | 1u << i);
        before = g_taken[level];
        __asm__ volatile("nop; nop; nop; nop");
        held += (g_taken[level] == before) ? 1u : 0u;
        mask((uint16_t)(level - 1u));
        __asm__ volatile("nop; nop; nop; nop");
        good += (g_taken[level] == before + 1u) ? 1u : 0u;
        others += (INTREQR & 1u << i) != 0u ? 1u : 0u;
        mask(7u);
        INTENA = 0x7FFFu;
    }
    check("each request at its level", good, 14u);
    check("and not over a mask that has it", held, 14u);
    check("cleared by a write", others, 0u);
    check("by no other's vector", g_taken[0], 0u);

    /* all of them at once are had from the highest down */
    INTREQ = 0x7FFFu;
    for (uint32_t i = 0u; i < 8u; i++) {
        g_taken[i] = 0u;
    }
    INTENA = 0xFFF7u & ~0x2000u;
    INTREQ = 0x9FF7u;
    mask(0u);
    __asm__ volatile("nop; nop; nop; nop");
    mask(7u);
    INTENA = 0x7FFFu;
    check("all at once", g_taken[1] | g_taken[3] << 4 | g_taken[4] << 8 | g_taken[5] << 12,
          0x1111u);
}

/* ------------------------------------------------------------------ */
/* Clocks                                                              */
/* ------------------------------------------------------------------ */

static uint32_t line(void)
{
    uint32_t v = VPOSR & 7u;

    v = v << 8 | VHPOSR >> 8;
    if ((VPOSR & 7u) != v >> 8) { /* it went by 255 in between */
        return line();
    }
    return v;
}

/* Until line n next begins: or one soon after it, where an interrupt's handler
 * was there for all of it. */
static void wait_line(uint32_t n)
{
    while (line() - n < 8u) {
    }
    while (line() - n >= 8u) {
    }
}

static void timer_from(volatile uint8_t *cia)
{
    cia[0x100u * CRA] = 0u;
    cia[0x100u * TALO] = 0xFFu;
    cia[0x100u * TAHI] = 0xFFu;
    cia[0x100u * CRA] = 0x11u; /* go, from there */
}

static uint32_t timer_since(volatile uint8_t *cia)
{
    cia[0x100u * CRA] = 0u;
    return 0xFFFFu - ((uint32_t)cia[0x100u * TAHI] << 8 | cia[0x100u * TALO]);
}

static void test_clocks(void)
{
    uint32_t t, last = 0u, most = 0u;

    wait_line(50u);
    timer_from(&CIA_B(0));
    wait_line(150u);
    t = timer_since(&CIA_B(0));
    about("E clocks in 100 lines", t, 4530u, 4550u); /* 4540 */
    wait_line(150u);
    CIA_B(TODHI) = 0u;
    CIA_B(TODMID) = 0u;
    CIA_B(TODLO) = 0u;
    wait_line(150u);
    wait_line(140u); /* two frames but ten lines */
    t = CIA_B(TODHI);
    t = t << 8 | CIA_B(TODMID);
    t = t << 8 | CIA_B(TODLO);
    about("lines in two frames, less ten", t, 615u, 617u);
    CIA_A(TODHI) = 0u;
    CIA_A(TODMID) = 0u;
    CIA_A(TODLO) = 0u;
    for (uint32_t i = 0u; i < 5u; i++) {
        wait_line(20u);
    }
    (void)CIA_A(TODHI);
    (void)CIA_A(TODMID);
    check("frames, by the other", CIA_A(TODLO), 5u);
    wait_line(300u);
    while ((t = line()) >= last) {
        last = t;
        most = t;
    }
    check("the last line of a long frame", most, 312u);

    /* with interlace it is long and short in turn */
    CUSTOM(0x100) = 4u;
    wait_line(20u);
    t = VPOSR >> 15;
    wait_line(20u);
    check("one kind of frame", (VPOSR >> 15) ^ t, 1u);
    CUSTOM(0x100) = 0u;
    CUSTOM(0x02A) = 0x8000u;

    /* a CIA's timers interrupt, once */
    mask(0u);
    CIA_A(ICR) = 0x7Fu;
    CIA_B(ICR) = 0x7Fu;
    (void)CIA_A(ICR);
    (void)CIA_B(ICR);
    g_icr[0] = g_icr[1] = 0u;
    INTREQ = 0x7FFFu;
    g_taken[2] = g_taken[6] = 0u;
    CIA_A(ICR) = 0x82u;
    CIA_B(ICR) = 0x81u;
    INTENA = 0xE008u;
    CIA_A(TBLO) = 100u;
    CIA_A(TBHI) = 0u; /* which starts a one-shot */
    CIA_A(CRB) = 0x19u;
    CIA_B(TALO) = 200u;
    CIA_B(CRA) = 0x19u;
    CIA_B(TAHI) = 0u;
    wait_line(100u);
    wait_line(101u);
    check("a timer of A's", g_taken[2] << 8 | g_icr[0], 0x182u);
    check("a timer of B's", g_taken[6] << 8 | g_icr[1], 0x181u);
    CIA_A(ICR) = 0x02u;
    CIA_B(ICR) = 0x01u;
    INTENA = 0x7FFFu;
    mask(7u);
}

/* ------------------------------------------------------------------ */
/* Which chips                                                         */
/* ------------------------------------------------------------------ */

static void test_chips(void)
{
    uint32_t v = 0u;

    says("Agnus", VPOSR >> 8 & 0x7Fu);
    INTENA = 0x7FFFu; /* what a chip that does not answer leaves on the bus */
    says("Denise", CUSTOM(0x07C) & 0xFFu);
    *(volatile uint8_t *)0xDE1000u = 0u; /* Gayle's number, a bit a time */
    for (uint32_t i = 0u; i < 8u; i++) {
        v = v << 1 | *(volatile uint8_t *)0xDE1000u >> 7;
    }
    says("Gayle", v);
}

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

#define FREE 0x40000u /* chip memory that no variable is in */

static uint32_t g_fast; /* memory that the chips have no part of, or 0 */

static bool holds(uint32_t at)
{
    volatile uint16_t *const p = (volatile uint16_t *)at;
    const uint16_t was = *p;
    bool good;

    *p = 0x5AA5u;
    CUSTOM(0x180) = 0u; /* so that the bus does not remember it */
    good = *p == 0x5AA5u;
    *p = 0xA55Au;
    CUSTOM(0x180) = 0xFFFu;
    good = good && *p == 0xA55Au;
    *p = was;
    return good;
}

static void test_memory(void)
{
    volatile uint16_t *const low = (volatile uint16_t *)FREE;
    uint32_t size = 256u;
    uint32_t slow = 0u;
    uint32_t board;
    uint32_t bad = 0u;

    *low = 0x1234u;
    while (size < 2048u) { /* where does it begin again? */
        volatile uint16_t *const p = (volatile uint16_t *)(FREE + (size << 10));

        *p = 0x4321u;
        if (*low == 0x4321u) {
            break;
        }
        size <<= 1;
    }
    says("KB of chip memory", size);
    while (slow < 1536u && holds(0xC00000u + (slow << 10))) {
        slow += 256u;
    }
    says("KB of the slow", slow);
    INTENA = 0xAAAAu;
    says("whether the chips are where there is no more of it",
         CUSTOM(0xC80000u - 0xDFF000u + 0x1C) == 0x2AAAu);
    INTENA = 0x7FFFu;

    /* the board that the expansion's chain offers */
    {
        const volatile uint8_t *const z = (const volatile uint8_t *)0xE80000u;
        const uint32_t type = (z[0] & 0xF0u) | z[2] >> 4;
        const uint32_t maker = 0xFFFFu ^ (((uint32_t)(z[0x10] & 0xF0u) << 8) |
                                          ((uint32_t)(z[0x12] & 0xF0u) << 4) |
                                          (z[0x14] & 0xF0u) | z[0x16] >> 4);

        says("a board of memory", type);
        says("its maker", maker);
        if (type != 0xFFu) {
            *(volatile uint8_t *)0xE8004Au = 0x00u;
            *(volatile uint8_t *)0xE80048u = 0x20u;
        }
        check("and none after it", z[0] & 0xF0u, 0xF0u);
    }
    board = 0u;
    while (board < 8u && holds(0x200000u + (board << 20)) && holds(0x2FFFFEu + (board << 20))) {
        board++;
    }
    says("MB there", board);
    /* and a 3000's or a 4000's own, down from the end of its place; with 24
     * lines of address that is the ROM, which holds nothing */
    size = 0u;
    while (size < 16u && holds(0x07F00000u - (size << 20))) {
        size++;
    }
    says("MB by the processor", size);
    g_fast = (board != 0u) ? 0x200000u : (size != 0u) ? 0x07F00000u : 0u;
    if (g_fast != 0u) {
        g_seed = 1u;
        for (uint32_t i = 0u; i < 0x20000u; i += 4u) {
            *(volatile uint32_t *)(g_fast + i) = next();
        }
        g_seed = 1u;
        for (uint32_t i = 0u; i < 0x20000u; i += 4u) {
            bad += (*(volatile uint32_t *)(g_fast + i) != next()) ? 1u : 0u;
        }
    }
    check("128 KB of it", bad, 0u);
}

/* ------------------------------------------------------------------ */
/* The Copper                                                          */
/* ------------------------------------------------------------------ */

static uint16_t g_list[256];

static void copper(const uint16_t *w, uint32_t n)
{
    DMACON = 0x0080u;
    for (uint32_t i = 0u; i < n; i++) {
        g_list[i] = w[i];
    }
    g_list[n] = 0xFFFFu;
    g_list[n + 1u] = 0xFFFEu;
    set_long(0x080u, (uint32_t)&g_list[0]);
}

static void test_copper(void)
{
    static const uint16_t k_lines[] = {
        0x6401u, 0xFFFEu, 0x009Cu, 0x8010u, /* line 100 */
        0xC801u, 0xFFFEu, 0x009Cu, 0x8010u, /* 200 */
        0xFFDFu, 0xFFFEu, 0x1401u, 0xFFFEu, 0x009Cu, 0x8010u, /* and 276 */
    };
    static const uint16_t k_skip[] = {
        0x5001u, 0xFFFEu, 0x4001u, 0xFFFFu, 0x009Eu, 0x8001u, /* passed: skipped */
        0x6001u, 0xFFFFu, 0x009Eu, 0x8002u,                   /* not yet: done */
    };
    static const uint16_t k_other[] = {0x009Eu, 0x8004u, 0x008Au, 0u, 0x009Eu, 0x8008u};
    static const uint16_t k_second[] = {0x009Eu, 0x8010u, 0xFFFFu, 0xFFFEu};
    uint32_t seen[3];

    copper(k_lines, 14u);
    wait_line(20u);
    DMACON = 0x8280u;
    CUSTOM(0x088) = 0u;
    INTREQ = 0x7FFFu;
    INTENA = 0xC010u;
    mask(0u);
    g_taken[3] = 0u;
    for (uint32_t i = 0u; i < 3u; i++) {
        while (g_taken[3] == i) {
        }
        seen[i] = g_beam[3];
    }
    mask(7u);
    INTENA = 0x7FFFu;
    check("the Copper's lines", (seen[0] >> 8) << 16 | (seen[1] >> 8) << 8 | seen[2] >> 8,
          0x64C814u);
    says("how far into one", seen[0] & 0xFFu);

    ADKCON = 0x00FFu;
    copper(k_skip, 10u);
    wait_line(20u);
    DMACON = 0x8280u;
    CUSTOM(0x088) = 0u;
    wait_line(100u);
    check("what it skips", ADKCONR & 0xFFu, 2u);

    ADKCON = 0x00FFu;
    copper(k_other, 6u);
    for (uint32_t i = 0u; i < 4u; i++) {
        g_list[128u + i] = k_second[i];
    }
    set_long(0x084u, (uint32_t)&g_list[128]);
    DMACON = 0x8280u;
    wait_line(100u);
    check("and its other list", ADKCONR & 0xFFu, 0x14u);
    ADKCON = 0x00FFu;
    DMACON = 0x0080u;
}

/* ------------------------------------------------------------------ */
/* The blitter                                                         */
/* ------------------------------------------------------------------ */

#define BUSY() ((DMACONR & 0x4000u) != 0u)

static void blit_wait(void)
{
    while (BUSY()) {
    }
}

static uint16_t *const g_src = (uint16_t *)(FREE + 0x1000u);
static uint16_t *const g_got = (uint16_t *)(FREE + 0x8000u);
static uint16_t *const g_want = (uint16_t *)(FREE + 0x10000u);

static uint32_t minterms(uint32_t lf, uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t v = 0u;

    for (uint32_t i = 0u; i < 8u; i++) {
        if ((lf >> i & 1u) != 0u) {
            v |= ((i & 4u) != 0u ? a : ~a) & ((i & 2u) != 0u ? b : ~b) &
                 ((i & 1u) != 0u ? c : ~c);
        }
    }
    return v & 0xFFFFu;
}

static void test_blitter(void)
{
    uint32_t bad = 0u, zeros = 0u;

    for (uint32_t i = 0u; i < 0x1800u; i++) {
        g_src[i] = (uint16_t)next();
    }
    DMACON = 0x8240u;
    for (uint32_t round = 0u; round < 60u; round++) {
        const uint32_t wide = 1u + next() % 12u;
        const uint32_t high = 1u + next() % 12u;
        const uint32_t as = next() & 15u, bs = next() & 15u;
        const uint32_t lf = (round % 8u == 7u) ? 0u : next() & 0xFFu;
        const uint16_t first = (uint16_t)next(), last = (uint16_t)next();
        const uint32_t ap = next() % 1000u, bp = 1000u + next() % 1000u;
        const uint32_t cp = 2000u + next() % 1000u;
        const uint32_t gap = next() % 4u;
        uint32_t a_old = 0u, b_old = 0u, all = 0u;

        for (uint32_t i = 0u; i < 400u; i++) {
            g_got[i] = g_want[i] = (uint16_t)i;
        }
        for (uint32_t y = 0u; y < high; y++) {
            for (uint32_t x = 0u; x < wide; x++) {
                const uint32_t n = y * (wide + gap) + x;
                uint32_t a = g_src[ap + n];
                const uint32_t b = g_src[bp + n];
                uint32_t v;

                a &= (x == 0u) ? first : 0xFFFFu;
                a &= (x + 1u == wide) ? last : 0xFFFFu;
                v = minterms(lf, (a_old << 16 | a) >> as, (b_old << 16 | b) >> bs,
                             g_src[cp + n]);
                a_old = a;
                b_old = b;
                g_want[n] = (uint16_t)v;
                all |= v;
            }
        }
        blit_wait();
        CUSTOM(0x040) = (uint16_t)(as << 12 | 0x0F00u | lf);
        CUSTOM(0x042) = (uint16_t)(bs << 12);
        CUSTOM(0x044) = first;
        CUSTOM(0x046) = last;
        set_long(0x050u, (uint32_t)&g_src[ap]);
        set_long(0x04Cu, (uint32_t)&g_src[bp]);
        set_long(0x048u, (uint32_t)&g_src[cp]);
        set_long(0x054u, (uint32_t)&g_got[0]);
        for (uint32_t i = 0u; i < 4u; i++) {
            CUSTOM(0x060u + 2u * i) = (uint16_t)(2u * gap);
        }
        CUSTOM(0x058) = (uint16_t)(high << 6 | wide);
        blit_wait();
        zeros += ((DMACONR & 0x2000u) != 0u) == (all == 0u) ? 1u : 0u;
        for (uint32_t i = 0u; i < 400u; i++) {
            bad += (g_got[i] != g_want[i]) ? 1u : 0u;
        }
    }
    check("60 blits, by the program's own reckoning", bad, 0u);
    check("and whether any left a bit", zeros, 60u);

    /* it is beside the processor, not before it: the end is not there yet */
    for (uint32_t i = 0u; i < 0x4000u; i++) {
        g_got[i] = 0x1111u;
    }
    INTREQ = 0x7FFFu;
    INTENA = 0xC040u;
    g_taken[3] = 0u;
    mask(0u);
    CUSTOM(0x040) = 0x0100u | 0xFFu; /* all ones, to D alone */
    CUSTOM(0x042) = 0u;
    set_long(0x054u, (uint32_t)&g_got[0]);
    CUSTOM(0x066) = 0u;
    timer_from(&CIA_B(0));
    CUSTOM(0x058) = 256u << 6; /* 64 words wide */
    bad = ((volatile uint16_t *)g_got)[0x3FFFu];
    while (g_taken[3] == 0u) {
    }
    zeros = timer_since(&CIA_B(0));
    mask(7u);
    INTENA = 0x7FFFu;
    check("the last word as it starts", bad, 0x1111u);
    check("and when it has said that it is done", g_got[0x3FFF], 0xFFFFu);
    about("E clocks for 16,384 words", zeros, 6500u, 7400u);
}

/* ------------------------------------------------------------------ */
/* Who has the bus                                                     */
/* ------------------------------------------------------------------ */

static uint32_t timed_spin(uint32_t (*f)(uint32_t))
{
    wait_line(60u);
    timer_from(&CIA_B(0));
    (void)f(1500u);
    return timer_since(&CIA_B(0));
}

static void test_bus(void)
{
    static const uint16_t k_con[] = {0u, 0x4000u, 0x5000u, 0x6000u, 0xA000u, 0xC000u};
    static const char *const k_name[] = {
        "with no planes",        "with 4 of low resolution", "with 5",
        "with 6",                "with 2 of high",           "with 4 of high",
    };
    uint32_t (*const in_chip)(uint32_t) = (uint32_t (*)(uint32_t))(FREE + 0x100u);
    uint32_t (*const in_fast)(uint32_t) = (uint32_t (*)(uint32_t))(g_fast + 0x100u);
    const uint8_t *from = (const uint8_t *)spin;
    uint32_t t[6];
    uint32_t f;

    for (uint32_t i = 0u; from + i < spin_end; i++) {
        ((uint8_t *)in_chip)[i] = from[i];
        ((uint8_t *)in_fast)[i] = from[i];
    }
    CUSTOM(0x08E) = 0x2C81u;
    CUSTOM(0x090) = 0x2CC1u;
    CUSTOM(0x092) = 0x0038u;
    CUSTOM(0x094) = 0x00D0u;
    DMACON = 0x8300u;
    for (uint32_t i = 0u; i < 6u; i++) {
        CUSTOM(0x100) = k_con[i];
        t[i] = timed_spin(in_chip);
        says(k_name[i], t[i]);
    }
    f = timed_spin(in_fast);
    says("from the other memory, with those", f);
    CUSTOM(0x100) = 0u;
    DMACON = 0x0100u;
    check("four planes are free", t[1], t[0]);
    check("five are not, nor six, nor high resolution's",
          (t[2] > t[1]) + (t[3] > t[2]) + (t[5] > 2u * t[4] && t[5] > t[3]), 3u);
    check("and the other does not mind", f <= t[0], 1u);
}

/* ------------------------------------------------------------------ */
/* Sound, sprites                                                      */
/* ------------------------------------------------------------------ */

static void test_audio(void)
{
    static uint16_t wave[4] = {0x7F7Fu, 0x8080u, 0x7F7Fu, 0x8080u};
    uint32_t n;

    set_long(0x0B0u, (uint32_t)wave); /* voice 1 */
    CUSTOM(0x0B4) = 2u;
    CUSTOM(0x0B6) = 200u;
    CUSTOM(0x0B8) = 64u;
    INTREQ = 0x7FFFu;
    INTENA = 0xC100u;
    g_taken[4] = 0u;
    DMACON = 0x8202u;
    mask(0u);
    wait_line(10u);
    n = g_taken[4];
    for (uint32_t i = 0u; i < 5u; i++) {
        wait_line(10u);
    }
    n = g_taken[4] - n;
    mask(7u);
    INTENA = 0x7FFFu;
    DMACON = 0x0002u;
    about("ends of a sound in 5 frames", n, 443u, 445u); /* 71,051 * 5 / 800 */
}

static void test_sprites(void)
{
    static uint16_t one[10], two[10], none[20];
    uint32_t hit[2];

    /* a plane, or Denise shows no sprite in the line; nothing is in it */
    CUSTOM(0x100) = 0x1000u;
    CUSTOM(0x08E) = 0x2C81u;
    CUSTOM(0x090) = 0x2CC1u;
    CUSTOM(0x092) = 0x0038u;
    CUSTOM(0x094) = 0x00D0u;
    CUSTOM(0x108) = (uint16_t)-40; /* one line, again and again */
    CUSTOM(0x098) = 0u;

    for (uint32_t apart = 0u; apart < 2u; apart++) {
        const uint32_t x = apart * 40u;

        for (uint32_t i = 2u; i < 8u; i++) {
            one[i] = two[i] = 0xFFFFu;
        }
        one[0] = 0x6480u; /* lines 100 to 102 */
        one[1] = 0x6700u;
        two[0] = (uint16_t)(0x6480u + x / 2u);
        two[1] = 0x6700u;
        wait_line(5u);
        set_long(0x120u, (uint32_t)one);
        set_long(0x128u, (uint32_t)two); /* sprite 2: of the next pair */
        set_long(0x124u, (uint32_t)&one[8]);
        for (uint32_t i = 0x12Cu; i < 0x140u; i += 4u) {
            set_long(i, (uint32_t)&one[8]);
        }
        set_long(0x0E0u, (uint32_t)none);
        DMACON = 0x8320u;
        (void)CLXDAT;
        wait_line(120u);
        hit[apart] = CLXDAT;
        DMACON = 0x0120u;
    }
    CUSTOM(0x100) = 0u;
    CUSTOM(0x108) = 0u;
    check("two sprites that touch", hit[0] & 0x7E00u, 0x0200u);
    check("and do not", hit[1] & 0x7E00u, 0u);
}

/* ------------------------------------------------------------------ */
/* The disk                                                            */
/* ------------------------------------------------------------------ */

#define TRACK ((uint16_t *)(FREE + 0x20000u))
#define SECTORS 11u

static void lines_a_while(uint32_t n)
{
    while (n-- != 0u) {
        const uint8_t was = CIA_B(TODLO);

        while (CIA_B(TODLO) == was) {
        }
    }
}

static uint8_t g_port = 0xFFu;

static void port(uint8_t v)
{
    CIA_B(PRB) = g_port = v;
}

static void head(uint32_t from, uint32_t to)
{
    while (from != to) {
        port((uint8_t)((from > to) ? g_port | 2u : g_port & ~2u));
        port((uint8_t)(g_port & ~1u));
        port((uint8_t)(g_port | 1u));
        from += (from > to) ? -1u : 1u;
        lines_a_while(48u); /* 3 ms */
    }
    lines_a_while(240u);
}

static bool transfer(uint16_t length)
{
    INTREQ = 0x1002u;
    set_long(0x020u, (uint32_t)TRACK);
    DMACON = 0x8210u;
    CUSTOM(0x024) = 0x4000u;
    CUSTOM(0x024) = length;
    CUSTOM(0x024) = length;
    for (uint32_t i = 0u; i < 8000u; i++) {
        if ((INTREQR & 2u) != 0u) {
            CUSTOM(0x024) = 0x4000u;
            return true;
        }
        lines_a_while(1u);
    }
    CUSTOM(0x024) = 0x4000u;
    return false;
}

static uint32_t joined(const uint16_t *p, uint32_t apart)
{
    const uint32_t odd = (uint32_t)p[0] << 16 | p[1];
    const uint32_t even = (uint32_t)p[apart] << 16 | p[apart + 1u];

    return (odd & 0x55555555u) << 1 | (even & 0x55555555u);
}

/* The sectors of a track as romtest.py filled them: by one seed after another,
 * from the beginning of the disk. */
static uint32_t good_sectors(uint32_t track)
{
    uint32_t seen = 0u;

    CUSTOM(0x07E) = 0x4489u;
    ADKCON = 0x7F00u;
    ADKCON = 0x9500u;
    if (!transfer(0x8000u | 6800u)) {
        return 0u;
    }
    for (uint32_t i = 0u; i + 542u < 6800u; i++) {
        uint32_t info, s;
        bool good = true;

        if (TRACK[i] != 0x4489u || TRACK[i + 1u] == 0x4489u) {
            continue;
        }
        info = joined(&TRACK[i + 1u], 2u);
        s = info >> 8 & 0xFFu;
        if (info >> 16 != (0xFF00u | track) || s >= SECTORS) {
            continue;
        }
        g_seed = 1u + SECTORS * track + s;
        for (uint32_t n = 0u; n < 128u; n++) {
            good = joined(&TRACK[i + 29u + 2u * n], 256u) == next() && good;
        }
        seen |= good ? 1u << s : 0u;
    }
    return seen;
}

static uint16_t *g_pen;

static void cells(uint32_t v) /* the even bits of it, and the clocks */
{
    uint32_t c = v & 0x55555555u;

    c |= ~(c << 1 | c >> 1 | (uint32_t)g_pen[-1] << 31) & 0xAAAAAAAAu;
    *g_pen++ = (uint16_t)(c >> 16);
    *g_pen++ = (uint16_t)c;
}

static void write_track(uint32_t track, uint32_t seed)
{
    static uint32_t data[128];

    g_pen = TRACK;
    *g_pen++ = 0xAAAAu;
    for (uint32_t s = 0u; s < SECTORS; s++) {
        const uint32_t info = 0xFF000000u | track << 16 | s << 8 | (SECTORS - s);
        uint32_t sum = (info ^ info >> 1) & 0x55555555u;

        cells(0u);
        *g_pen++ = 0x4489u;
        *g_pen++ = 0x4489u;
        cells(info >> 1);
        cells(info);
        for (uint32_t i = 0u; i < 8u; i++) {
            cells(0u);
        }
        cells(sum >> 1);
        cells(sum);
        g_seed = seed + s;
        sum = 0u;
        for (uint32_t i = 0u; i < 128u; i++) {
            data[i] = next();
            sum ^= (data[i] ^ data[i] >> 1) & 0x55555555u;
        }
        cells(sum >> 1);
        cells(sum);
        for (uint32_t i = 0u; i < 128u; i++) {
            cells(data[i] >> 1);
        }
        for (uint32_t i = 0u; i < 128u; i++) {
            cells(data[i]);
        }
    }
    cells(0u);
}

static void test_disk(void)
{
    static const uint8_t k_tracks[] = {0u, 1u, 40u, 159u};
    uint32_t at = 0u;

    CIA_B(DDRB) = 0xFFu;
    port(0xFFu);
    port(0x7Fu); /* the motor, and then the drive */
    port(0x77u);
    check("a drive at track 0", CIA_A(PRA) & 0x10u, 0u);
    for (uint32_t i = 0u; i < 60u && (CIA_A(PRA) & 0x20u) != 0u; i++) {
        lines_a_while(313u);
    }
    check("up to speed", CIA_A(PRA) & 0x20u, 0u);
    for (uint32_t i = 0u; i < 4u; i++) {
        const uint32_t track = k_tracks[i];

        head(at, track / 2u);
        at = track / 2u;
        port((uint8_t)((track % 2u != 0u) ? g_port & ~4u : g_port | 4u));
        print("track ");
        number(track);
        check("'s sectors", good_sectors(track), 0x7FFu);
    }
    write_track(159u, 5000u);
    ADKCON = 0x7F00u;
    ADKCON = 0x9100u;
    check("a track is written", transfer((uint16_t)(0xC000u | (g_pen - TRACK))), 1u);
    lines_a_while(100u);
    head(at, 0u); /* and it is kept */
    port(0xFFu);
    port(0xF7u); /* the motor off */
    port(0xFFu);
}

/* ------------------------------------------------------------------ */

/* The keyboard has said that it is there and nobody has answered: it sends ones
 * until somebody does, that the last byte was lost, and then what it had. */
static void test_keyboard(void)
{
    uint32_t n = 0u;

    CIA_B(TODHI) = 0u; /* its lines are what the answer is timed by */
    CIA_B(TODMID) = 0u;
    CIA_B(TODLO) = 0u;

    (void)CIA_A(ICR);
    CIA_A(CRA) = 0u;
    CIA_A(ICR) = 0x88u;
    INTREQ = 0x7FFFu;
    INTENA = 0xC008u;
    g_listen = true;
    mask(0u);
    for (uint32_t i = 0u; i < 100u && (g_keys == 0u || g_key[(g_keys - 1u) & 15u] != 0xFEu); i++) {
        wait_line(30u);
    }
    mask(7u);
    INTENA = 0x7FFFu;
    g_listen = false;
    while (n + 3u < g_keys && g_key[n] == 0xFFu) {
        n++;
    }
    check("the keyboard's first codes, one of them lost",
          (uint32_t)g_key[n] << 16 | (uint32_t)g_key[n + 1u] << 8 | g_key[n + 2u], 0xF9FDFEu);
    check("and no more", g_keys, n + 3u);
}

int main(void)
{
    static void (*const k_vec[])(void) = {level1, level2, level3, level4,
                                          level5, level6, level7};

    for (uint32_t i = 0u; i < 7u; i++) {
        vectors[25u + i] = k_vec[i];
    }
    SERPER = 30u; /* 115,000 bits a second */
    print("AMIGA-ROM-TEST\n");
    test_chips();
    test_memory();
    test_interrupts();
    test_clocks();
    test_copper();
    test_blitter();
    test_bus();
    test_audio();
    test_sprites();
    test_keyboard();
    test_disk();

    INTENA = 0xC001u;
    DMACON = 0x8210u;
    sent();
    check("RESET, and what is at 0 then", do_reset(), 0x00040000u);
    SERPER = 30u;
    check("the interrupts it leaves", INTENAR, 0u);
    check("and the DMA", DMACONR & 0x07FFu, 0u);
    print("failures ");
    number(g_failed);
    print("\nAMIGA-ROM-TEST-END\n");
    sent();
    return 0;
}
