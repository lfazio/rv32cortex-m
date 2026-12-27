/* SPDX-License-Identifier: Apache-2.0 */
/*
 * pins.c - a lamp of three colours, a button, and what an error does to an
 * output: the ports of an RH850/U2B from a program of its own.
 *
 * The pins are those Renesas's starter kit has them on: the lamp on P02_3
 * (red), P02_8 (green) and P02_10 (blue), the button on P14_0. On a Nucleo
 * they are its own lamps and its button, and wherever the emulator reports
 * them they can be watched (scripts/pins-watch.py).
 *
 * First what a program can ask of the ports by itself: their protection,
 * that a pin reads back what drives it, open drain and pull, and the two
 * ways to the ECM -- its checker's error output on P32_3, read by PPR as
 * section 56 says to, and P32_1 let go by error trigger 0. Then the lamp,
 * 30 steps of a twentieth of a second, and the pins left as they are:
 * everything a run does to them is the same in each, however long it takes.
 *
 * Built by CC-RH (scripts/g4mh-build-guest.sh); the .bin beside this is the
 * committed build. Link address and vector table are that script's.
 */

#define UART_THR (*(volatile unsigned char *)0x10000000u)

#define R16(a) (*(volatile unsigned short *)(a))
#define R32(a) (*(volatile unsigned *)(a))

#define PORT 0xFFD90000u
#define P(n) R16(PORT + 0x40u * (n))
#define PSR(n) R32(PORT + 0x40u * (n) + 0x04u)
#define PNOT(n) R16(PORT + 0x40u * (n) + 0x08u)
#define PPR(n) R16(PORT + 0x40u * (n) + 0x0Cu)
#define PINV(n) R16(PORT + 0x40u * (n) + 0x30u)
#define PCR(n, m) R32(PORT + 0x2000u + 0x40u * (n) + 4u * (m))
#define PSFC(n) R16(PORT + 0x40u * (n) + 0x6000u)
#define PKCPROT R32(PORT + 0x2F40u)
#define PWE R32(PORT + 0x2F44u)

#define PCR_PM 0x00000010u
#define PCR_PMC 0x00000040u
#define PCR_P 0x00001000u
#define PCR_PIBC 0x00010000u
#define PCR_PBDC 0x00020000u
#define PCR_PD 0x00040000u
#define PCR_PU 0x00080000u
#define PCR_PODC 0x10000000u
#define ALT(n) ((n)-1u) /* PFCEAE, PFCAE, PFCE and PFC, from bit 3 to 0 */

#define ECM 0xFFCCD000u
#define ECMM (ECM + 0x1000u)
#define ECMC (ECM + 0x2000u)
#define ECMKCPROT R32(ECM + 0x4B4u)
#define ECMPEM R32(ECM + 0x740u)
#define ECMESSTC0 R32(ECM + 0x478u)
#define EST(half) R32((half) + 0x00u) /* the error output, set */
#define ECT(half) R32((half) + 0x04u) /* and cleared */
#define ETS0(half) R32((half) + 0x08u) /* trigger 0, the same */
#define ETC0(half) R32((half) + 0x0Cu)

/* LTSC, at 80 MHz with the PLL that a program in RAM starts under. */
#define LTSCTCS R32(0xFFC78100u + 0x10u)
#define LTSCCNTL R32(0xFFC78100u + 0x40u)
#define TWENTIETH 4000000u
#define STEPS 30u

/* See guest.c on the fence. */
/* clang-format off */
#pragma inline_asm halt_
static void halt_(void)
{
    halt
}
/* clang-format on */

static void puts_(const char *s)
{
    while (*s != '\0') {
        UART_THR = (unsigned char)*s++;
    }
}

static void hex_(unsigned v)
{
    int i;

    for (i = 28; i >= 0; i -= 4) {
        UART_THR = (unsigned char)"0123456789abcdef"[(v >> i) & 15u];
    }
}

static unsigned g_checks;
static unsigned g_failures;

static void check(const char *what, unsigned got, unsigned want)
{
    g_checks++;
    if (got != want) {
        g_failures++;
        puts_("FAIL ");
        puts_(what);
        puts_(" got ");
        hex_(got);
        puts_(" want ");
        hex_(want);
        puts_("\n");
    }
}

static unsigned level(unsigned n, unsigned m)
{
    return (PPR(n) >> m) & 1u;
}

static void protection(void)
{
    PINV(32) = 2u;
    check("PINV32 locked", PINV(32), 0u);
    PCR(2, 3) = 0u;
    check("PCR2_3 locked", PCR(2, 3), PCR_PM);
    PWE = 0xFFFFFFFFu;
    check("PWE without its key", PWE, 0u);
    PKCPROT = 0xA5A5A501u;
    PWE = 0xFFFFFFFFu;
    PKCPROT = 0xA5A5A500u;
    check("PWE", PWE, 0x00795EFDu);
    PINV(32) = 2u;
    check("PINV32", PINV(32), 2u);
    PINV(32) = 0u;
}

/* P32_2 with nothing on it but itself. */
static void one_pin(void)
{
    PCR(32, 2) = PCR_PBDC; /* an output, its input buffer on */
    check("P32_2 low", level(32u, 2u), 0u);
    PSR(32) = 0x00040004u;
    check("P32_2 high", level(32u, 2u), 1u);
    PNOT(32) = 4u;
    check("P32_2 turned over", level(32u, 2u), 0u);
    PSR(32) = 0x00000004u; /* a mask of none */
    check("P32_2 left alone", level(32u, 2u), 0u);
    PCR(32, 2) = PCR_PBDC | PCR_PODC; /* open drain: low, or nothing */
    check("P32_2 open drain, 0", level(32u, 2u), 0u);
    PCR(32, 2) = PCR_PBDC | PCR_PODC | PCR_P;
    check("P32_2 open drain, 1", level(32u, 2u), 0u);
    PCR(32, 2) = PCR_PM | PCR_PIBC | PCR_PU;
    check("P32_2 pulled up", level(32u, 2u), 1u);
    PCR(32, 2) = PCR_PM | PCR_PIBC | PCR_PU | PCR_PD;
    check("P32_2 pulled down", level(32u, 2u), 0u);
    PCR(32, 2) = PCR_PM;
}

static void with_the_ecm(void)
{
    ECMKCPROT = 0xA5A5A501u;
    ECMPEM = 3u; /* the halves differ between two writes */

    /* The checker's output is low until it is cleared. */
    PCR(32, 3) = PCR_PMC | ALT(6u) | PCR_PBDC;
    check("ERROROUT_C out of reset", level(32u, 3u), 0u);
    ECT(ECMM) = 1u;
    ECT(ECMC) = 1u;
    check("ERROROUT_C cleared", level(32u, 3u), 1u);
    EST(ECMM) = 1u;
    check("ERROROUT_C, the master's", level(32u, 3u), 1u);
    EST(ECMC) = 1u;
    check("ERROROUT_C set", level(32u, 3u), 0u);
    ECMESSTC0 = 4u;
    ECT(ECMM) = 1u;
    ECT(ECMC) = 1u;
    check("ERROROUT_C cleared again", level(32u, 3u), 1u);

    PCR(32, 1) = PCR_P | PCR_PBDC;
    PSFC(32) = 2u; /* by trigger 0 */
    check("P32_1 driven", level(32u, 1u), 1u);
    ETS0(ECMM) = 1u;
    check("P32_1 let go", level(32u, 1u), 0u);
    ECMESSTC0 = 8u;
    ETC0(ECMM) = 1u;
    check("P32_1 driven again", level(32u, 1u), 1u);
    ECMPEM = 0u;
}

void main(void)
{
    static const unsigned char pin[3] = {3u, 8u, 10u};
    unsigned was = 2u;
    unsigned at;
    unsigned i;

    puts_("PINS\n");
    protection();
    one_pin();
    with_the_ecm();

    PCR(14, 0) = PCR_PM | PCR_PIBC;
    for (i = 0u; i < 3u; i++) {
        PCR(2, pin[i]) = 0u;
    }
    LTSCTCS = 1u;
    at = LTSCCNTL;
    for (i = 0u; i < STEPS; i++) {
        const unsigned bit = 1u << pin[i % 3u];

        PSR(2) = 0x05080000u | bit; /* this one and no other */
        while (LTSCCNTL - at < TWENTIETH) {
            const unsigned now = level(14u, 0u);

            if (now != was) {
                was = now;
                puts_(now != 0u ? "button 1\n" : "button 0\n");
            }
        }
        at += TWENTIETH;
    }
    check("the lamp", P(2), 1u << 10);

    puts_("PINS-END checks ");
    hex_(g_checks);
    puts_(" failures ");
    hex_(g_failures);
    puts_("\n");
    halt_();
}
