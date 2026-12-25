/* SPDX-License-Identifier: Apache-2.0 */
/*
 * falcon.c - what only an Atari Falcon has, by the calls its operating
 * system has for it: the video modes, the signal processor, the matrix of
 * the sound. The registers are written by the system, EmuTOS or TOS 4.04,
 * and what comes of it is looked at here.
 *
 * boot-emutos.py puts it in the AUTO folder and checks its lines.
 */

#include "report.h"

#define VsetMode(m) XBIOS(W(88), W(m))
#define VgetMonitor() XBIOS(W(89))
#define VgetSize(m) XBIOS(W(91), W(m))

#define Dsp_BlkUnpacked(in, n, out, m) XBIOS(W(98), L(in), L(n), L(out), L(m))
#define Dsp_GetWordSize() XBIOS(W(103))
#define Dsp_Lock() XBIOS(W(104))
#define Dsp_Unlock() XBIOS(W(105))
#define Dsp_ExecProg(p, n, ability) XBIOS(W(109), L(p), L(n), W(ability))

#define Locksnd() XBIOS(W(128))
#define Unlocksnd() XBIOS(W(129))
#define Setbuffer(which, from, to) XBIOS(W(131), W(which), L(from), L(to))
#define Setmode(m) XBIOS(W(132), W(m))
#define Settracks(play, record) XBIOS(W(133), W(play), W(record))
#define Setmontracks(n) XBIOS(W(134), W(n))
#define Setinterrupt(which, when) XBIOS(W(135), W(which), W(when))
#define Buffoper(m) XBIOS(W(136), W(m))
#define Dsptristate(tx, rx) XBIOS(W(137), W(tx), W(rx))
#define Devconnect(from, to, clock, prescale, how) \
    XBIOS(W(139), W(from), W(to), W(clock), W(prescale), W(how))
#define Sndstatus(reset) XBIOS(W(140), W(reset))

enum { MONO, RGB, VGA, TV };
enum { DMAPLAY, DSPXMIT, EXTINP, ADC };
enum { DMAREC = 1, DSPRECV = 2, EXTOUT = 4, DAC = 8 };
enum { CLK25M, CLKEXT, CLK32M };
enum { HANDSHAKE, NO_SHAKE };

/* A mode's word. */
#define COL80 0x08u
#define ON_VGA 0x10u
#define PAL 0x20u
#define OVERSCAN 0x40u
#define STMODES 0x80u
#define VERTFLAG 0x100u /* interlaced, or on a VGA monitor each line twice */

#define VIDEL(off) (*(volatile uint8_t *)(0xFFFF8200u + (off)))
#define SOUND(off) (*(volatile uint8_t *)(0xFFFF8900u + (off)))

#define WORDS 2048u
static uint16_t g_play[WORDS] __attribute__((aligned(4)));
static uint16_t g_record[WORDS] __attribute__((aligned(4)));
static uint32_t g_in[256];
static uint32_t g_out[256];

/* ------------------------------------------------------------------ */
/* The picture                                                         */
/* ------------------------------------------------------------------ */

static uint32_t video_at(void)
{
    return (uint32_t)VIDEL(5) << 16 | (uint32_t)VIDEL(7) << 8 | VIDEL(9);
}

/* The bytes a field reads: how far the address gets from where the picture
 * starts. An interlaced picture's two fields end a line apart, and the last
 * bytes are read ahead of being shown. */
static uint32_t bytes_shown(uint32_t base, uint32_t fields)
{
    uint32_t most = 0u;

    while (fields-- != 0u) {
        const uint32_t frame = *(volatile uint32_t *)0x466u;

        while (*(volatile uint32_t *)0x466u == frame) {
            const uint32_t a = video_at();

            /* three bytes, one after the other: only if it stands still */
            if (a == video_at() && a - base > most && a - base < 0x200000u) {
                most = a - base;
            }
        }
    }
    return most;
}

/* Every mode the monitor can have: the system says how large its picture is,
 * and the chip that has been told of it reads as much. */
static void test_modes(void)
{
    const uint32_t monitor = (uint32_t)VgetMonitor();
    const uint32_t was = (uint32_t)VsetMode(-1) & 0xFFFFu;
    const uint32_t base =
        (uint32_t)VIDEL(1) << 16 | (uint32_t)VIDEL(3) << 8 | VIDEL(13);
    uint32_t modes = 0u;
    uint32_t wrong = 0u;
    uint32_t first = 0u;
    uint32_t sum = 0u;

    for (uint32_t bits = 0u; bits < 0x80u && monitor != MONO; bits++) {
        const uint32_t depth = bits & 7u;
        const uint32_t more = bits >> 3;
        const uint32_t mode = depth | ((more & 1u) != 0u ? COL80 : 0u) |
                              ((more & 2u) != 0u ? VERTFLAG : 0u) |
                              ((more & 4u) != 0u ? STMODES : 0u) |
                              ((more & 8u) != 0u && monitor != VGA ? OVERSCAN : 0u) |
                              ((more & 8u) != 0u && monitor == VGA ? 0x8000u : 0u) |
                              ((monitor == VGA) ? ON_VGA : PAL);
        /* an ST's modes: 320 pixels of 16 colours, 640 of 4 or 2 */
        const uint32_t st = mode & (STMODES | COL80 | VERTFLAG | OVERSCAN | 7u);
        const uint32_t twice = (monitor == VGA) ? VERTFLAG : 0u;
        uint32_t size;
        uint32_t seen;

        if (depth > 4u || mode >= 0x8000u || (depth == 0u && (mode & COL80) == 0u) ||
            (monitor == VGA && depth == 4u && (mode & COL80) != 0u)) {
            continue;
        }
        if ((mode & STMODES) != 0u && st != (STMODES | twice | 2u) &&
            st != (STMODES | twice | COL80 | 1u) &&
            st != (STMODES | (VERTFLAG - twice) | COL80)) {
            continue;
        }
        (void)VsetMode(mode);
        Vsync();
        Vsync();
        size = (uint32_t)VgetSize(mode);
        seen = bytes_shown(base, ((mode & VERTFLAG) != 0u && monitor != VGA) ? 3u : 2u);
        modes++;
        sum += size;
        if (seen < size || seen - size > 1536u) {
            wrong++;
            first = (first != 0u) ? first : mode << 16 | seen / 16u;
        }
    }
    (void)VsetMode(was);
    Vsync();
    check("video modes",
          modes == ((monitor == MONO) ? 0u : (monitor == VGA) ? 19u : 39u), modes);
    check("of the wrong size", wrong == 0u, first);
    check("KB in all of them", monitor == MONO || sum > 1000000u, sum / 1024u);
}

/* ------------------------------------------------------------------ */
/* The signal processor                                                */
/* ------------------------------------------------------------------ */

/* Blocks of a program: the memory, the address, the words; three bytes a
 * word. */
#define T(w) (uint8_t)((w) >> 16), (uint8_t)((w) >> 8), (uint8_t)(w)
#define BLOCK(a, n) T(0u), T(a), T(n)
#define START BLOCK(0u, 2u), T(0x0AF080u), T(0x000040u) /* JMP >$40 */

/* JCLR #n,X:<<$FFxx,*: wait for a bit of a peripheral's. */
#define WAIT(n, reg, at) T(0x0A8080u | ((reg) & 0x3Fu) << 8 | (n)), T(at)
#define SET(reg, v) T(0x08F480u | ((reg) & 0x3Fu)), T(v)
#define TO_X0(reg) T(0x084400u | ((reg) & 0x3Fu))
#define FROM_A1(reg) T(0x08CC00u | ((reg) & 0x3Fu))
#define A_IS_X0 T(0x208E00u)
#define ADD_X0 T(0x200040u)
#define JMP(a) T(0x0C0000u | (a))

/* Three times each word of the host's, back to it. */
static const uint8_t k_triple[] = {
    START,
    BLOCK(0x40u, 12u),
    SET(0xE0u, 1u),             /* 40 */
    WAIT(0u, 0xE9u, 0x42u),     /* 42: the host has sent one */
    TO_X0(0xEBu),               /* 44 */
    A_IS_X0,
    ADD_X0,
    ADD_X0,
    WAIT(1u, 0xE9u, 0x48u),     /* 48: and has taken the last */
    FROM_A1(0xEBu),
    JMP(0x42u),
};

/* A pair of 16 bits on the matrix, each twice what it was. */
static const uint8_t k_double[] = {
    START,
    BLOCK(0x40u, 16u),
    SET(0xECu, 0x4100u),        /* 40: words of 16 bits, two to a frame */
    SET(0xEDu, 0x3800u),        /* 42: a network, both ways on */
    SET(0xE1u, 0x01F8u),        /* 44: port C is the serial one */
    WAIT(7u, 0xEEu, 0x46u),     /* 46: received */
    TO_X0(0xEFu),               /* 48 */
    A_IS_X0,
    ADD_X0,
    WAIT(6u, 0xEEu, 0x4Bu),     /* 4B: sent */
    FROM_A1(0xEFu),
    JMP(0x46u),
    T(0u),
};

static void test_dsp(void)
{
    uint32_t wrong = 0u;
    uint32_t x = 88172645u;

    check("bytes in a word of the DSP's", Dsp_GetWordSize() == 3, 3u);
    check("the DSP is nobody's", (int16_t)Dsp_Lock() == 0, 0u);
    (void)Dsp_ExecProg(k_triple, sizeof(k_triple) / 3u, 0x1234);
    for (uint32_t i = 0u; i < 256u; i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        g_in[i] = x & 0xFFFFFFu;
        g_out[i] = 0u;
    }
    /* one at a time: a block goes with no handshake but its first word's */
    for (uint32_t i = 0u; i < 256u; i++) {
        (void)Dsp_BlkUnpacked(&g_in[i], 1, &g_out[i], 1);
        wrong += (g_out[i] & 0xFFFFFFu) != ((3u * g_in[i]) & 0xFFFFFFu);
    }
    check("words of the DSP's wrong", wrong == 0u, wrong);
}

/* ------------------------------------------------------------------ */
/* The sound                                                           */
/* ------------------------------------------------------------------ */

static volatile uint32_t g_frames;

static void __attribute__((interrupt_handler)) on_timer_a(void)
{
    g_frames++;
    *(volatile uint8_t *)0xFFFFFA0Fu = 0xDFu;
}

static uint32_t play_at(void)
{
    return (uint32_t)SOUND(9) << 16 | (uint32_t)SOUND(11) << 8 | SOUND(13);
}

/* 200ths of a second for a buffer to be played so many times, of sixteen
 * bits in stereo: from one of its ends to another. */
static uint32_t time_of(uint32_t clock, uint32_t prescale, uint32_t frames)
{
    uint32_t hz;
    uint32_t from;

    (void)Devconnect(DMAPLAY, DAC, clock, prescale, NO_SHAKE);
    g_frames = 0u;
    from = HZ_200;
    (void)Buffoper(3);
    while (g_frames == 0u && HZ_200 - from < 400u) {
    }
    hz = HZ_200;
    while (g_frames < frames + 1u && HZ_200 - hz < 800u) {
    }
    hz = HZ_200 - hz;
    (void)Buffoper(0);
    return hz;
}

static void test_rates(void)
{
    static const uint8_t k_by[] = {1u, 2u, 3u, 4u, 5u, 7u, 9u, 11u};
    uint32_t wrong = 0u;
    uint32_t first = 0u;

    (void)Setbuffer(0, g_play, g_play + WORDS);
    (void)Setmode(1);
    (void)Settracks(0, 0);
    (void)Setmontracks(0);
    (void)Setinterrupt(0, 1); /* timer A, when a buffer has been played */
    Xbtimer(0, 8, 1, on_timer_a);
    for (uint32_t clock = CLK25M; clock <= CLK32M; clock += 2u) {
        const uint32_t rate = (clock == CLK25M) ? 98340u : 125332u;

        for (uint32_t i = 0u; i < sizeof(k_by); i++) {
            /* about half a second, of 1024 pairs a buffer */
            const uint32_t frames = rate / (k_by[i] + 1u) / 2048u;
            const uint32_t due = frames * 1024u * 200u / (rate / (k_by[i] + 1u));
            const uint32_t hz = time_of(clock, k_by[i], frames);

            if (hz + 1u < due || hz > due + 2u) {
                wrong++;
                first = (first != 0u) ? first : clock << 16 | k_by[i] << 8 | hz;
            }
        }
    }
    check("sample rates wrong", wrong == 0u, first);

    (void)Buffoper(1);
    for (uint32_t from = HZ_200; HZ_200 - from < 20u;) {
    }
    check("played once, and stopped", (Buffoper(-1) & 1) == 0, (uint32_t)Buffoper(-1));
    check("where it started", play_at() == (uint32_t)g_play, play_at() - (uint32_t)g_play);
    Xbtimer(0, 0, 0, on_timer_a);
}

/* What was recorded is `by` times what was played, from some pair of it on:
 * how much of it, in words, and where from. */
static uint32_t agrees(uint32_t by, uint32_t *late)
{
    for (*late = 0u; *late < 64u; *late += 1u) {
        uint32_t n = 0u;

        while (n < WORDS - *late &&
               g_record[*late + n] == (uint16_t)(by * g_play[n])) {
            n++;
        }
        if (n > WORDS / 2u) {
            return n;
        }
    }
    return 0u;
}

static void record(void)
{
    uint32_t from = HZ_200;

    for (uint32_t i = 0u; i < WORDS; i++) {
        g_record[i] = 0xDEADu;
    }
    (void)Setbuffer(0, g_play, g_play + WORDS);
    (void)Setbuffer(1, g_record, g_record + WORDS);
    (void)Buffoper(5);
    while ((Buffoper(-1) & 4) != 0 && HZ_200 - from < 400u) {
    }
    (void)Buffoper(0);
}

static void test_matrix(void)
{
    uint32_t late;
    uint32_t n;

    for (uint32_t i = 0u; i < WORDS; i++) {
        g_play[i] = (uint16_t)(i * 13u + 1u);
    }
    (void)Setmode(1);
    (void)Settracks(0, 0);
    (void)Devconnect(DMAPLAY, DMAREC, CLK25M, 1, NO_SHAKE);
    record();
    n = agrees(1u, &late);
    check("words played and recorded", n + late == WORDS, n);
    check("and none before them", late == 0u, late);

    (void)Settracks(3, 3); /* all eight words of a frame */
    record();
    n = agrees(1u, &late);
    check("the same of four pairs", n + late == WORDS, n);
    (void)Settracks(0, 0);

    /* through the DSP, which is a frame or so behind */
    (void)Dsptristate(1, 1);
    (void)Devconnect(DMAPLAY, DSPRECV, CLK25M, 1, NO_SHAKE);
    (void)Devconnect(DSPXMIT, DMAREC, CLK25M, 1, NO_SHAKE);
    (void)Dsp_ExecProg(k_double, sizeof(k_double) / 3u, 0x1235);
    for (uint32_t from = HZ_200; HZ_200 - from < 4u;) {
    }
    record();
    n = agrees(2u, &late);
    check("words the DSP made twice as large", n >= WORDS - 8u, n);
    check("so many words late, by twos", (late & 1u) == 0u, late);

    (void)Devconnect(DMAPLAY, DSPRECV, CLK32M, 3, HANDSHAKE);
    (void)Devconnect(DSPXMIT, DMAREC, CLK32M, 3, HANDSHAKE);
    record();
    n = agrees(2u, &late);
    check("and when it asks for them", n >= WORDS - 8u, n);
    (void)Dsptristate(0, 0);
    (void)Dsp_Unlock();
}

int main(void)
{
    out("FALCON-TEST\n");
    Super(0);
    test_modes();
    test_dsp();
    check("the sound is nobody's", Locksnd() == 1, 1u);
    (void)Sndstatus(1);
    test_rates();
    test_matrix();
    (void)Unlocksnd();
    finish("FALCON-TEST-END\n");
}
