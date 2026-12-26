/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_dsp56001.c - the Falcon's signal processor.
 *
 * What an instruction computes is tests/m68k-check/dsp.py's to ask, by the
 * hundred thousand. Here are the examples the user's manual works out with
 * their numbers before and after (appendix A, by instruction), and what a
 * case of a few instructions does not reach: the host port, the serial one,
 * interrupts, the bootstrap and the time a waiting loop takes.
 */

#include "tests.h"

#include "m68k/dsp56001.h"

#include <string.h>
#include <time.h>

#define X DSP56001_X
#define Y DSP56001_Y
#define P DSP56001_P

/* The operations beside the moves, for the accumulator A; | 8 for B. */
enum {
    ABS = 0x26,
    ADD_X = 0x20,
    ADD_X0 = 0x40,
    ADD_BA = 0x10,
    AND_X0 = 0x46,
    CLR = 0x13,
    EOR_X0 = 0x43,
    LSL = 0x33,
    LSR = 0x23,
    NEG = 0x36,
    TFR_BA = 0x01,
    TST = 0x03
};
#define TO_B 8u
#define ALONE 0x200000u /* no move beside it */

#define NOP 0x000000u
#define RTI 0x000004u
#define SWI 0x000006u
#define RTS 0x00000Cu
#define ILLEGAL 0x000005u
#define RESET 0x000084u
#define WAIT 0x000086u
#define STOP 0x000087u
#define ENDDO 0x00008Cu
#define JMP(a) (0x0C0000u | (a))
#define JSR(a) (0x0D0000u | (a))
#define REP(n) (0x0600A0u | (n) << 8)
/* MOVE (R0)+ and the like */
#define UP(r) (0x205800u | (r) << 8)

/* The peripherals' words. */
#define PBC 0xFFE0u
#define PCC 0xFFE1u
#define PCDDR 0xFFE3u
#define PCD 0xFFE5u
#define HCR 0xFFE8u
#define HSR 0xFFE9u
#define HDATA 0xFFEBu
#define CRA 0xFFECu
#define CRB 0xFFEDu
#define SSISR 0xFFEEu
#define SSIDATA 0xFFEFu
#define BCR 0xFFFEu
#define IPR 0xFFFFu

#define OUTSIDE 0x4000u
#define BASE 0x40u /* where a test's program is, behind the vectors */

static dsp56001_t g_d;
static uint32_t g_out[DSP56001_SPACES][OUTSIDE];
static struct {
    uint32_t moved;
    bool on;
} g_hreq;

static void t_hreq(void *ctx, bool on)
{
    CHECK(ctx == &g_hreq);
    CHECK(on != g_hreq.on);
    g_hreq.on = on;
    g_hreq.moved++;
}

/* Let go of its reset in mode 0, with its program's first word next. */
static void fresh(void)
{
    memset(&g_d, 0, sizeof(g_d));
    memset(g_out, 0, sizeof(g_out));
    memset(&g_hreq, 0, sizeof(g_hreq));
    for (uint32_t i = 0u; i < DSP56001_SPACES; i++) {
        g_d.outside[i] = g_out[i];
        g_d.outside_mask[i] = OUTSIDE - 1u;
    }
    g_d.hreq = t_hreq;
    g_d.ctx = &g_hreq;
    dsp56001_init(&g_d);
    CHECK_EQ(g_d.state, DSP56001_STOPPED);
    dsp56001_reset(&g_d, false);
    CHECK_EQ(g_d.state, DSP56001_RUNNING);
    CHECK_EQ(g_d.pc, 0u);
    g_d.bcr = 0u;
    g_d.pc = BASE;
}

static uint32_t reg(uint32_t code)
{
    return dsp56001_peek(&g_d, code);
}

static void set(uint32_t code, uint32_t v)
{
    dsp56001_poke(&g_d, code, v);
}

static uint64_t acc(uint32_t which)
{
    return (uint64_t)g_d.acc[which] & 0xFFFFFFFFFFFFFFull;
}

static void set_acc(uint32_t which, uint64_t v)
{
    g_d.acc[which] = (int64_t)(v << 8) >> 8;
}

static uint32_t mem(uint32_t space, uint32_t a)
{
    return dsp56001_peek_mem(&g_d, space, (uint16_t)a);
}

static void put(uint32_t space, uint32_t a, uint32_t v)
{
    dsp56001_poke_mem(&g_d, space, (uint16_t)a, v);
}

static void program(uint32_t a, const uint32_t *words, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        put(P, a + i, words[i]);
    }
}
#define PROGRAM(a, ...)                                                                \
    program(a, (const uint32_t[]){__VA_ARGS__},                                        \
            sizeof((const uint32_t[]){__VA_ARGS__}) / sizeof(uint32_t))

/* So many instructions, and the periods they took. */
static uint64_t steps(uint32_t n)
{
    const uint64_t was = g_d.cycles;

    while (n-- > 0u) {
        dsp56001_run(&g_d, g_d.cycles + 1u);
    }
    return g_d.cycles - was;
}

/* The words of one instruction where the program is, done. */
static uint64_t one(uint32_t op, uint32_t ext)
{
    put(P, g_d.pc, op);
    put(P, g_d.pc + 1u, ext);
    return steps(1u);
}

/* The status before an example, 0300, and its flags after it. */
#define FLAGS() (g_d.sr & 0xFFu)

static void test_examples_alu(void)
{
    fresh();
    set_acc(0u, 0xFFFFFFFFFFFFF2ull); /* ABS A  #$123456,X0  A,Y0 */
    CHECK_EQ64(one(0x10B426u, 0x123456u), 4u);
    CHECK_EQ64(acc(0u), 0x0Eu);
    CHECK_EQ(reg(DSP56001_X0), 0x123456u);
    CHECK_EQ(reg(DSP56001_Y0), 0xFFFFFFu);
    set_acc(0u, 0x80000000000000ull); /* the note: it cannot be expressed */
    g_d.sr = 0x300u;
    CHECK_EQ64(one(ALONE | ABS, 0u), 2u);
    CHECK_EQ64(acc(0u), 0x80000000000000ull);
    CHECK_EQ(FLAGS() & (DSP56001_SR_V | DSP56001_SR_L), DSP56001_SR_V | DSP56001_SR_L);

    fresh(); /* ADD X0,A  A,X1  A,Y:(R1)+ */
    set(DSP56001_X0, 0xFFFFFFu);
    set_acc(0u, 0x00000100000000ull);
    set(DSP56001_R0 + 1u, 0x20u);
    CHECK_EQ64(one(0x165940u, 0u), 2u);
    CHECK_EQ64(acc(0u), 0x000000FF000000ull);
    CHECK_EQ(reg(DSP56001_X1), 0x000100u); /* the previous result, both */
    CHECK_EQ(mem(Y, 0x20u), 0x000100u);
    CHECK_EQ(g_d.r[1], 0x21u);

    fresh(); /* ADDL A,B  #$0,R0 */
    set_acc(0u, 0x123u);
    set_acc(1u, 0x00005000000000ull);
    g_d.r[0] = 0x5555u;
    (void)one(0x30001Au, 0u);
    CHECK_EQ64(acc(1u), 0x0000A000000123ull);
    CHECK_EQ64(acc(0u), 0x123u);
    CHECK_EQ(g_d.r[0], 0u);

    fresh(); /* ADDR B,A  X0,X:(R1)+N1  Y0,Y:(R4)- */
    set_acc(0u, 0x800000002468ACull);
    set_acc(1u, 0x00013570000000ull);
    set(DSP56001_X0, 0xABCDEFu);
    set(DSP56001_Y0, 0x13579Bu);
    g_d.r[1] = 0x10u;
    g_d.n[1] = 5u;
    g_d.r[4] = 0x30u;
    CHECK_EQ64(one(0xA00902u, 0u), 2u);
    CHECK_EQ64(acc(0u), 0xC0013570123456ull);
    CHECK_EQ(mem(X, 0x10u), 0xABCDEFu);
    CHECK_EQ(mem(Y, 0x30u), 0x13579Bu);
    CHECK_EQ(g_d.r[1], 0x15u);
    CHECK_EQ(g_d.r[4], 0x2Fu);

    fresh(); /* AND X0,A  (R5)-N5 */
    set(DSP56001_X0, 0xFF0000u);
    set_acc(0u, 0x00123456789ABCull);
    g_d.r[5] = 0x100u;
    g_d.n[5] = 0x10u;
    (void)one(0x204546u, 0u);
    CHECK_EQ64(acc(0u), 0x00120000789ABCull);
    CHECK_EQ(g_d.r[5], 0xF0u);

    fresh(); /* ASL A  (R3)- */
    set_acc(0u, 0xA5012345012345ull);
    (void)one(0x205332u, 0u);
    CHECK_EQ64(acc(0u), 0x4A02468A02468Aull);
    CHECK_EQ(g_d.sr, 0x0373u);
    CHECK_EQ(g_d.r[3], 0xFFFFu);

    fresh(); /* ASR B  X:-(R3),R3: the loaded one wins */
    set_acc(1u, 0xA8A86420A86421ull);
    g_d.r[3] = 0x21u;
    put(X, 0x20u, 0x001234u);
    CHECK_EQ64(one(0x63FB2Au, 0u), 4u);
    CHECK_EQ64(acc(1u), 0xD4543210543210ull);
    CHECK_EQ(g_d.sr, 0x0329u);
    CHECK_EQ(g_d.r[3], 0x1234u);

    fresh(); /* CLR A  #$7F,N0 */
    set_acc(0u, 0x123456789ABCDEull);
    (void)one(0x387F13u, 0u);
    CHECK_EQ64(acc(0u), 0u);
    CHECK_EQ(g_d.n[0], 0x7Fu);

    fresh(); /* CMP Y0,B  X0,X:(R6)+N6  Y1,Y:(R0)- */
    set_acc(1u, 0x00000020000000ull);
    set(DSP56001_Y0, 0x24u);
    set(DSP56001_X0, 0x111111u);
    set(DSP56001_Y0 + 1u, 0x222222u);
    g_d.r[6] = 0x40u;
    g_d.n[6] = 2u;
    g_d.r[0] = 0x50u;
    (void)one(0xA10E5Du, 0u);
    CHECK_EQ64(acc(1u), 0x00000020000000ull);
    CHECK_EQ(g_d.sr, 0x0319u);
    CHECK_EQ(mem(X, 0x40u), 0x111111u);
    CHECK_EQ(mem(Y, 0x50u), 0x222222u);
    CHECK_EQ(g_d.r[6], 0x42u);
    CHECK_EQ(g_d.r[0], 0x4Fu);

    fresh(); /* CMPM X1,A  BA,L:-(R4) */
    set_acc(0u, 0x00000006000000ull);
    set_acc(1u, 0x00000007000000ull);
    set(DSP56001_X1, 0xFFFFF7u);
    g_d.r[4] = 0x11u;
    (void)one(0x4B7C67u, 0u);
    CHECK_EQ64(acc(0u), 0x00000006000000ull);
    CHECK_EQ(g_d.sr, 0x0319u);
    CHECK_EQ(mem(X, 0x10u), 7u);
    CHECK_EQ(mem(Y, 0x10u), 6u);

    fresh(); /* EOR Y1,B  (R2)+ */
    set(DSP56001_Y0 + 1u, 3u);
    set_acc(1u, 0x00000005000000ull);
    (void)one(0x205A7Bu, 0u);
    CHECK_EQ64(acc(1u), 0x00000006000000ull);
    CHECK_EQ(g_d.r[2], 1u);

    fresh(); /* LSL B  #$7F,R0 */
    set_acc(1u, 0x00F0123413579Bull);
    (void)one(0x307F3Bu, 0u);
    CHECK_EQ64(acc(1u), 0x00E0246813579Bull);
    CHECK_EQ(g_d.sr, 0x0309u);
    CHECK_EQ(g_d.r[0], 0x7Fu);

    fresh(); /* LSR A  A1,N4 */
    set_acc(0u, 0x37444445828180ull);
    (void)one(0x219C23u, 0u);
    CHECK_EQ64(acc(0u), 0x37222222828180ull);
    CHECK_EQ(g_d.sr, 0x0301u);
    CHECK_EQ(g_d.n[4], 0x4445u);

    fresh(); /* NEG B  X1,X:(R3)+  Y:(R6)-,A */
    set_acc(1u, 0x00123456789ABCull);
    set(DSP56001_X1, 0x314159u);
    g_d.r[3] = 0x22u;
    g_d.r[6] = 0x33u;
    put(Y, 0x33u, 0x876543u);
    (void)one(0xE65B3Eu, 0u);
    CHECK_EQ64(acc(1u), 0xFFEDCBA9876544ull);
    CHECK_EQ64(acc(0u), 0xFF876543000000ull);
    CHECK_EQ(mem(X, 0x22u), 0x314159u);
    CHECK_EQ(g_d.r[3], 0x23u);
    CHECK_EQ(g_d.r[6], 0x32u);

    fresh(); /* NOT A  AB,L:(R2)+ */
    set_acc(0u, 0x00123456789ABCull);
    set_acc(1u, 0x00654321000000ull);
    (void)one(0x4A5A17u, 0u);
    CHECK_EQ64(acc(0u), 0x00EDCBA9789ABCull);
    CHECK_EQ(mem(X, 0u), 0x123456u);
    CHECK_EQ(mem(Y, 0u), 0x654321u);

    fresh(); /* OR Y1,B  BA,L:$1234 */
    set(DSP56001_Y0 + 1u, 0xFF0000u);
    set_acc(1u, 0x00123456789ABCull);
    set_acc(0u, 0x00222222000000ull);
    (void)one(0x4B707Au, 0x1234u);
    CHECK_EQ64(acc(1u), 0x00FF3456789ABCull);
    CHECK_EQ(mem(X, 0x1234u), 0x123456u);
    CHECK_EQ(mem(Y, 0x1234u), 0x222222u);

    fresh(); /* ROL A, ROR B: through the carry */
    g_d.sr = 0x301u;
    (void)one(0x200037u, 0u);
    CHECK_EQ64(acc(0u), 0x00000001000000ull);
    CHECK_EQ(g_d.sr, 0x0300u);
    set_acc(1u, 0x00000001222222ull);
    (void)one(0x20002Fu, 0u);
    CHECK_EQ64(acc(1u), 0x222222u);
    CHECK_EQ(g_d.sr, 0x0305u);

    fresh(); /* SUB X1,A  X:(R2)+N2,R0 */
    set(DSP56001_X1, 3u);
    set_acc(0u, 0x00000058242424ull);
    g_d.r[2] = 8u;
    g_d.n[2] = 0xFFFFu;
    put(X, 8u, 0x789ABCu);
    (void)one(0x60CA64u, 0u);
    CHECK_EQ64(acc(0u), 0x00000055242424ull);
    CHECK_EQ(g_d.r[0], 0x9ABCu);
    CHECK_EQ(g_d.r[2], 7u);

    fresh(); /* SUBL A,B  Y:(R5+N5),R7 */
    set_acc(0u, 0x00004000000000ull);
    set_acc(1u, 0x00005000000000ull);
    g_d.r[5] = 8u;
    g_d.n[5] = 4u;
    put(Y, 12u, 0x4321u);
    CHECK_EQ64(one(0x6FED1Eu, 0u), 4u);
    CHECK_EQ64(acc(1u), 0x00006000000000ull);
    CHECK_EQ(g_d.r[7], 0x4321u);
    CHECK_EQ(g_d.r[5], 8u);

    fresh(); /* SUBR B,A  N5,Y:-(R5) */
    set_acc(0u, 0x800000002468ACull);
    set_acc(1u, 0x123456u);
    g_d.r[5] = 8u;
    g_d.n[5] = 4u;
    (void)one(0x7D7D06u, 0u);
    CHECK_EQ64(acc(0u), 0xC0000000000000ull);
    CHECK_EQ(mem(Y, 7u), 4u);

    fresh(); /* TFR A,B  A,X1  Y:(R4+N4),Y0: only the move is limited */
    set_acc(0u, 0x0123456789ABCDull);
    set_acc(1u, 0xFFFFFFFFFFFFFFull);
    (void)one(0x14EC09u, 0u);
    CHECK_EQ64(acc(1u), 0x0123456789ABCDull);
    CHECK_EQ(reg(DSP56001_X1), 0x7FFFFFu);
    CHECK_EQ(g_d.sr, 0x0340u);

    fresh(); /* TST A */
    set_acc(0u, 0x01020304000000ull);
    (void)one(ALONE | TST, 0u);
    CHECK_EQ(g_d.sr, 0x0330u);

    fresh(); /* CMP X0,A; TGT X0,A  R0,R1: a minimum is kept */
    set(DSP56001_X0, 5u);
    set_acc(0u, 0x00000009000000ull);
    g_d.r[0] = 0x77u;
    g_d.r[1] = 0x11u;
    (void)one(0x200045u, 0u);
    (void)one(0x037041u, 0u);
    CHECK_EQ64(acc(0u), 0x00000005000000ull);
    CHECK_EQ(g_d.r[1], 0x77u);
    g_d.r[1] = 0x11u; /* equal is not greater */
    (void)one(0x200045u, 0u);
    (void)one(0x037041u, 0u);
    CHECK_EQ(g_d.r[1], 0x11u);

    fresh(); /* ANDI #$FE,CCR; ORI #$8,MR */
    g_d.sr = 0x331u;
    (void)one(0x00FEB9u, 0u);
    CHECK_EQ(g_d.sr, 0x0330u);
    (void)one(0x0008F8u, 0u);
    CHECK_EQ(g_d.sr, 0x0B30u);
}

static void test_examples_mul(void)
{
    fresh(); /* MAC X0,X0,A  X:(R2)+N2,Y1 */
    set(DSP56001_X0, 0x123456u);
    set_acc(0u, 0x00100000000000ull);
    put(X, 0u, 0x7654u);
    (void)one(0x47CA82u, 0u);
    CHECK_EQ64(acc(0u), 0x001296CD9619C8ull);
    CHECK_EQ(reg(DSP56001_Y0 + 1u), 0x7654u);

    fresh(); /* MACR X0,Y0,B  B,X0  Y:(R4)+N4,Y0 */
    set(DSP56001_X0, 0x123456u);
    set(DSP56001_Y0, 0x123456u);
    set_acc(1u, 0x00100000000000ull);
    put(Y, 0u, 0x987654u);
    (void)one(0x18CCDBu, 0u);
    CHECK_EQ64(acc(1u), 0x001296CE000000ull);
    CHECK_EQ(reg(DSP56001_X0), 0x100000u);
    CHECK_EQ(reg(DSP56001_Y0), 0x987654u);

    fresh(); /* MACR -X0,Y0,A  Y1,N5 */
    set(DSP56001_X0, 0x123456u);
    set(DSP56001_Y0, 0x123456u);
    set(DSP56001_Y0 + 1u, 0x1234u);
    (void)one(0x20FDD7u, 0u);
    CHECK_EQ64(acc(0u), 0xFFFD6932000000ull); /* -(296CD:9619C8) */
    CHECK_EQ(g_d.n[5], 0x1234u);

    fresh(); /* MPY -X1,Y1,A  #$543210,Y0 */
    set(DSP56001_X1, 0x800000u);
    set(DSP56001_Y0 + 1u, 0xC00000u);
    CHECK_EQ64(one(0x46F4F4u, 0x543210u), 4u);
    CHECK_EQ64(acc(0u), 0xFFC00000000000ull);
    CHECK_EQ(reg(DSP56001_Y0), 0x543210u);

    fresh(); /* MPYR X1,Y0,A  X1,X:(R0)+  Y0,Y:(R4)+N4 */
    set(DSP56001_X1, 0x123123u);
    set(DSP56001_Y0, 0x456456u);
    g_d.r[0] = 0x1000u;
    g_d.r[4] = 0x100u;
    g_d.n[4] = 0x23u;
    (void)one(0x9418E1u, 0u);
    CHECK_EQ64(acc(0u), 0x0009DCBF000000ull);
    CHECK_EQ(mem(X, 0x1000u), 0x123123u);
    CHECK_EQ(mem(Y, 0x100u), 0x456456u);
    CHECK_EQ(g_d.r[0], 0x1001u);
    CHECK_EQ(g_d.r[4], 0x123u);

    fresh(); /* MPYR -Y0,Y0,B  (R3)-N3 */
    set(DSP56001_Y0, 0x654321u);
    (void)one(0x20439Du, 0u);
    CHECK_EQ64(acc(1u), 0xFFAFE3ED000000ull);

    /* RND A  #$123456,X1  B,Y1: its three cases, and a half with an odd
     * number before it goes up */
    static const uint64_t k_round[4][2] = {
        {0x00123456789ABCull, 0x00123456000000ull},
        {0x00123456800000ull, 0x00123456000000ull},
        {0x00123455800000ull, 0x00123456000000ull},
        {0x00123456800001ull, 0x00123457000000ull},
    };
    for (uint32_t i = 0u; i < 4u; i++) {
        fresh();
        set_acc(0u, k_round[i][0]);
        set_acc(1u, 0xFE000000000000ull);
        (void)one(0x17B411u, 0x123456u);
        CHECK_EQ64(acc(0u), k_round[i][1]);
        CHECK_EQ(reg(DSP56001_X1), 0x123456u);
        CHECK_EQ(reg(DSP56001_Y0 + 1u), 0x800000u);
    }
}

static void test_examples_moves(void)
{
    fresh(); /* MOVE X0,A1: that word alone */
    set(DSP56001_X0, 0x234567u);
    set_acc(0u, 0xFFFFFFFFFFFFFFull);
    (void)one(0x208C00u, 0u);
    CHECK_EQ64(acc(0u), 0xFF234567FFFFFFull);

    fresh(); /* a short number: an address's low byte, a fraction's high */
    (void)one(0x31182Eu, 0u);
    CHECK_EQ(g_d.r[1], 0x18u);
    (void)one(0x241800u, 0u);
    CHECK_EQ(reg(DSP56001_X0), 0x180000u);

    fresh(); /* RND B  (R3)+N3 */
    g_d.r[3] = 7u;
    g_d.n[3] = 4u;
    (void)one(0x204B19u, 0u);
    CHECK_EQ(g_d.r[3], 0xBu);

    fresh(); /* ASL A  R2,X:-(R2): the updated one is saved */
    g_d.r[2] = 0x1001u;
    CHECK_EQ64(one(0x627A32u, 0u), 4u);
    CHECK_EQ(g_d.r[2], 0x1000u);
    CHECK_EQ(mem(X, 0x1000u), 0x1000u);

    fresh(); /* X:R class I: CMPM Y0,A  A,X:$1234  A,Y0 */
    set_acc(0u, 0x00800000000000ull);
    (void)one(0x183057u, 0x1234u);
    CHECK_EQ64(acc(0u), 0x00800000000000ull);
    CHECK_EQ(mem(X, 0x1234u), 0x7FFFFFu);
    CHECK_EQ(reg(DSP56001_Y0), 0x7FFFFFu);

    fresh(); /* class II: MAC X0,Y0,A  B,X:(R1)+  X0,B */
    set(DSP56001_X0, 0x400000u);
    set(DSP56001_Y0, 0x600000u);
    set_acc(1u, 0xFF7FFFFF000000ull);
    g_d.r[1] = 0x1234u;
    (void)one(0x0919D2u, 0u);
    CHECK_EQ64(acc(0u), 0x00300000000000ull);
    CHECK_EQ64(acc(1u), 0x00400000000000ull);
    CHECK_EQ(mem(X, 0x1234u), 0x800000u);
    CHECK_EQ(g_d.r[1], 0x1235u);

    fresh(); /* EOR X0,B  #$123456,A */
    set_acc(0u, 0xFFFFFFFFFFFFFFull);
    (void)one(0x5EF44Bu, 0x123456u);
    CHECK_EQ64(acc(0u), 0x00123456000000ull);

    fresh(); /* R:Y class I: ADDL B,A  B,X1  Y:(R6)-N6,B */
    set_acc(1u, 0x80123456789ABCull);
    g_d.r[6] = 0x2020u;
    g_d.n[6] = 0x20u;
    put(Y, 0x2020u, 0x654321u);
    (void)one(0x1FC612u, 0u);
    CHECK_EQ64(acc(1u), 0x00654321000000ull);
    CHECK_EQ(reg(DSP56001_X1), 0x800000u);
    CHECK_EQ(g_d.r[6], 0x2000u);

    fresh(); /* class II: MAC X0,Y0,A  Y0,B  B,Y:(R1)+ */
    set(DSP56001_X0, 0x400000u);
    set(DSP56001_Y0, 0x600000u);
    set_acc(1u, 0x00800000000000ull);
    g_d.r[1] = 0x1234u;
    (void)one(0x0999D2u, 0u);
    CHECK_EQ64(acc(0u), 0x00300000000000ull);
    CHECK_EQ64(acc(1u), 0x00600000000000ull);
    CHECK_EQ(mem(Y, 0x1234u), 0x7FFFFFu);
    CHECK_EQ(g_d.r[1], 0x1235u);

    fresh(); /* CMP Y0,B  A,L:$1234 */
    set_acc(0u, 0x0123456789ABCDull);
    (void)one(0x48705Du, 0x1234u);
    CHECK_EQ64(acc(0u), 0x0123456789ABCDull);
    CHECK_EQ(mem(X, 0x1234u), 0x7FFFFFu);
    CHECK_EQ(mem(Y, 0x1234u), 0xFFFFFFu);

    fresh(); /* LUA (R0)+N0,R1 */
    g_d.r[0] = 3u;
    g_d.n[0] = 5u;
    g_d.r[1] = 4u;
    CHECK_EQ64(one(0x044811u, 0u), 4u);
    CHECK_EQ(g_d.r[1], 8u);
    CHECK_EQ(g_d.r[0], 3u);

    fresh(); /* MOVEC LC,X0; MOVEM P:(R5+N5),LC; MOVEP #$1113,X:<<$FFFE */
    set(DSP56001_LC, 0x100u);
    set(DSP56001_X0, 0x123456u);
    (void)one(0x0444BFu, 0u);
    CHECK_EQ(reg(DSP56001_X0), 0x100u);
    g_d.r[5] = 0x100u;
    g_d.n[5] = 0x10u;
    put(P, 0x110u, 0xAB0116u);
    CHECK_EQ64(one(0x07EDBFu, 0u), 8u);
    CHECK_EQ(g_d.lc, 0x116u);
    set(DSP56001_SR, 0x300u);
    (void)one(0x08F4BEu, 0x1113u);
    CHECK_EQ(g_d.bcr, 0x1113u);

    fresh(); /* one bit of the ports' registers, and of one inside */
    (void)one(0x0BA207u, 0u); /* BCHG #7,X:<<$FFE2 */
    CHECK_EQ(g_d.pbddr, 0x80u);
    CHECK_EQ(g_d.sr, 0x300u);
    (void)one(0x0BA207u, 0u);
    CHECK_EQ(g_d.pbddr, 0u);
    CHECK_EQ(g_d.sr, 0x301u);
    g_d.pbd = 0x7FFFu;
    g_d.pbddr = 0x7FFFu;
    (void)one(0x0AA40Eu, 0u); /* BCLR #14,X:<<$FFE4 */
    CHECK_EQ(g_d.pbd, 0x3FFFu);
    CHECK_EQ(g_d.sr, 0x301u);
    g_d.pcddr = 0x1FFu;
    (void)one(0x0AA520u, 0u); /* BSET #0,X:<<$FFE5 */
    CHECK_EQ(g_d.pcd, 1u);
    CHECK_EQ(g_d.sr, 0x300u);
    put(X, 0x10u, 2u);
    (void)one(0x0B1021u, 0u); /* BTST #1,X:<$10, and into A */
    CHECK_EQ(mem(X, 0x10u), 2u);
    CHECK_EQ(g_d.sr, 0x301u);
    (void)one(0x200037u, 0u);
    CHECK_EQ64(acc(0u), 0x00000001000000ull);
}

/* ADC and SBC: sums of 96 bits, in and out through L:. */
static void test_examples_long(void)
{
    static const uint32_t k_plus[] = {0x428000u, 0x488100u, 0x438200u, 0x498320u,
                                      0x400439u, 0x410500u};

    fresh();
    put(X, 0u, 0x800000u);
    put(X, 1u, 0x800000u);
    put(Y, 2u, 1u);
    put(Y, 3u, 1u);
    program(BASE, k_plus, 6u);
    CHECK_EQ64(steps(6u), 12u);
    CHECK_EQ64(acc(0u), 0xFF000000000000ull);
    CHECK_EQ64(acc(1u), 3u);
    CHECK_EQ(mem(X, 4u), 0u);
    CHECK_EQ(mem(Y, 4u), 0u);
    CHECK_EQ(mem(X, 5u), 0u);
    CHECK_EQ(mem(Y, 5u), 3u);

    fresh(); /* 3:0 less 1:800000000000 */
    set(DSP56001_X1, 0x800000u);
    set(DSP56001_Y0, 1u);
    set_acc(1u, 3u);
    (void)one(0x200024u, 0u);
    (void)one(0x20003Du, 0u);
    CHECK_EQ64(acc(1u), 1u);
    CHECK_EQ64(acc(0u) & 0xFFFFFFFFFFFFull, 0x800000000000ull);
}

/* DIV: the manual's division of four quadrants, its own numbers and then
 * any. A dividend of 48 bits is twice quotient times divisor and a rest. */
/* A carry in that is just enough, or just too much; and nought. */
static void test_carries(void)
{
    static const struct {
        uint32_t op, carry;
        uint64_t a, x, want;
        uint32_t flags; /* Z, N and C of them */
    } k_rows[] = {
        /* ADC X,A and SBC X,A, X being X1:X0 */
        {0x200021u, 1u, 0xFFFFFFFFFFFFFFu, 0u, 0u, 5u},
        {0x200021u, 0u, 0xFFFFFFFFFFFFFFu, 0u, 0xFFFFFFFFFFFFFFu, 8u},
        {0x200021u, 1u, 0xFFFFFFFFFFFFFEu, 0u, 0xFFFFFFFFFFFFFFu, 8u},
        {0x200021u, 1u, 0xFFFFFFFFFFFFFBu, 4u, 0u, 5u},
        {0x200025u, 1u, 5u, 5u, 0xFFFFFFFFFFFFFFu, 9u},
        {0x200025u, 0u, 5u, 5u, 0u, 4u},
        {0x200025u, 1u, 6u, 5u, 0u, 4u},
        {0x200025u, 1u, 7u, 5u, 1u, 0u},
        /* ASL A, whose carry is the sign it had */
        {0x200032u, 1u, 0u, 0u, 0u, 4u},
        {0x200032u, 0u, 0x80000000000000u, 0u, 0u, 5u},
        {0x200032u, 1u, 0x40000000000000u, 0u, 0x80000000000000u, 8u},
    };

    for (uint32_t i = 0u; i < sizeof(k_rows) / sizeof(k_rows[0]); i++) {
        fresh();
        set_acc(0u, k_rows[i].a);
        set(DSP56001_X0, (uint32_t)k_rows[i].x);
        g_d.sr = (uint16_t)(0x0300u | k_rows[i].carry);
        (void)one(k_rows[i].op, 0u);
        CHECK_EQ64(acc(0u), k_rows[i].want);
        CHECK_EQ(FLAGS() & 0x0Du, k_rows[i].flags);
    }
    /* DIV X0,A: a rest of nought is one more in the quotient */
    fresh();
    set_acc(0u, 0x00200000000000u);
    set(DSP56001_X0, 0x400000u);
    (void)one(0x018040u, 0u);
    CHECK_EQ64(acc(0u), 0u);
    CHECK_EQ(FLAGS() & 1u, 1u);
}

static void test_division(void)
{
    static const uint32_t k_divide[] = {
        0x21CF26u, 0x57004Bu, 0x00FEB9u, REP(0x18u), 0x018040u,         /* */
        0x200009u, 0x0E3048u, 0x20003Eu, 0x212549u,  0x20002Eu,         /* */
        0x200018u, 0x0A0097u, BASE + 15u, 0x290000u, 0x20003Eu, NOP, NOP,
    };
    uint32_t rng = 0x1234567u;

    CHECK_EQ(k_divide[6] & 0xFFFu, BASE + 8u);
    fresh();
    program(BASE, k_divide, 17u);
    set_acc(0u, 0x000E66D7F2832Cull);
    set(DSP56001_X0, 0x123456u);
    while (g_d.pc != BASE + 15u) {
        (void)steps(1u);
    }
    CHECK_EQ64(acc(0u), 0xFFEDCCAA654321ull);
    CHECK_EQ(reg(DSP56001_X1), 0x654321u);
    CHECK_EQ64(acc(1u), 0x00000100654321ull);
    CHECK_EQ(g_d.lc, 0u);
    for (uint32_t i = 0u; i < 4000u; i++) {
        int64_t by;
        int64_t what;
        int64_t quotient;
        int64_t rest;

        rng = rng * 1664525u + 1013904223u;
        by = (int64_t)(rng >> 8) - 0x800000;
        rng = rng * 1664525u + 1013904223u;
        if (by == 0) {
            continue;
        }
        what = (int64_t)((uint64_t)rng << 16 | (rng >> 13 & 0xFFFFu)) - (1ll << 47);
        what %= (by < 0 ? -by : by) * (1ll << 24);
        quotient = what / (2 * by); /* towards zero */
        rest = what - 2 * by * quotient;
        g_d.pc = BASE;
        set_acc(0u, (uint64_t)what);
        set(DSP56001_X0, (uint32_t)by & 0xFFFFFFu);
        while (g_d.pc != BASE + 15u) {
            (void)steps(1u);
        }
        CHECK_EQ(reg(DSP56001_X1), (uint32_t)quotient & 0xFFFFFFu);
        CHECK_EQ((uint32_t)(g_d.acc[1] >> 24), (uint32_t)rest);
    }
}

static void test_repeats(void)
{
    uint64_t want = 0u;

    fresh(); /* REP #$2F; NORM R3,A: 46 to the left */
    set_acc(0u, 1u);
    PROGRAM(BASE, REP(0x2Fu), 0x01DB15u, NOP);
    CHECK_EQ64(steps(48u), 4u + 47u * 2u);
    CHECK_EQ64(acc(0u), 0x00400000000000ull);
    CHECK_EQ(g_d.r[3], 0xFFD2u);
    CHECK_EQ(g_d.pc, BASE + 2u);

    fresh(); /* REP X0; MAC X1,Y1,A  X:(R1)+,X1  Y:(R4)+,Y1 */
    set(DSP56001_X0, 0xAB0100u);
    set(DSP56001_LC, 0x7777u);
    for (uint32_t i = 0u; i < 256u; i++) {
        put(X, i, 3u * i + 1u);
        put(Y, i, 5u * i + 2u);
        want += (i < 255u) ? 2u * (3u * i + 1u) * (5u * i + 2u) : 0u;
    }
    PROGRAM(BASE, 0x06C420u, 0xF599F2u);
    CHECK_EQ64(steps(257u), 4u + 256u * 2u);
    CHECK_EQ64(acc(0u), want);
    CHECK_EQ(g_d.r[1], 256u);
    CHECK_EQ(g_d.r[4], 256u);
    CHECK_EQ(g_d.lc, 0x7777u);

    fresh(); /* none is 65,536 */
    PROGRAM(BASE, REP(0u), UP(1u), UP(2u));
    CHECK_EQ64(steps(65537u), 4u + 65536u * 2u);
    CHECK_EQ(g_d.r[1], 0u);
    CHECK_EQ(g_d.pc, BASE + 2u);
    (void)steps(1u);
    CHECK_EQ(g_d.r[2], 1u);
}

/* DO: the manual's two loops one inside the other, ENDDO's example, and
 * what the stack holds meanwhile. */
static void test_loops(void)
{
    fresh(); /* DO #3,END1 { DO #4,END2 { MOVE A,X:(R0)+ } ADD A,B X:(R1)+,X0 } */
    set_acc(0u, 0x00000001000000ull);
    g_d.r[0] = 0x80u;
    g_d.la = 0x5678u;
    g_d.lc = 0x1234u;
    PROGRAM(BASE, 0x060380u, BASE + 5u, 0x060480u, BASE + 4u, 0x565800u, 0x44D918u, UP(2u));
    CHECK_EQ64(steps(1u), 6u);
    CHECK_EQ(g_d.sp, 2u);
    CHECK_EQ(g_d.la, BASE + 5u);
    CHECK_EQ(g_d.lc, 3u);
    CHECK_EQ(g_d.ssh[1], 0x5678u);
    CHECK_EQ(g_d.ssl[1], 0x1234u);
    CHECK_EQ(g_d.ssh[2], BASE + 2u);
    CHECK_EQ(g_d.ssl[2], 0x300u);
    CHECK_EQ(g_d.sr, 0x8300u);
    (void)steps(1u);
    CHECK_EQ(g_d.sp, 4u);
    CHECK_EQ(g_d.ssl[4], 0x8300u);
    CHECK_EQ64(steps(5u), 10u); /* no more than its instructions */
    CHECK_EQ(g_d.sp, 2u);
    CHECK_EQ(g_d.lc, 2u);
    CHECK_EQ(g_d.la, BASE + 5u);
    CHECK_EQ(g_d.pc, BASE + 2u);
    (void)steps(12u);
    CHECK_EQ(g_d.pc, BASE + 6u);
    CHECK_EQ(g_d.r[0], 0x80u + 12u);
    CHECK_EQ(g_d.r[1], 3u);
    CHECK_EQ64(acc(1u), 0x00000003000000ull);
    CHECK_EQ(g_d.sp, 0u);
    CHECK_EQ(g_d.sr & 0xFF00u, 0x300u);
    CHECK_EQ(g_d.la, 0x5678u);
    CHECK_EQ(g_d.lc, 0x1234u);

    fresh(); /* DO Y0,NEXT { MOVEC LC,A; CMP Y1,A; JNE; ENDDO; JMP NEXT; NOP } */
    set(DSP56001_Y0, 6u);
    set(DSP56001_Y0 + 1u, 4u);
    PROGRAM(BASE, 0x06C600u, BASE + 8u, 0x044EBFu, 0x200075u, 0x0E2000u | (BASE + 7u), ENDDO,
            JMP(BASE + 9u), UP(1u), UP(2u), 0x45F400u, 0x123456u);
    while (g_d.pc != BASE + 9u) {
        (void)steps(1u);
        CHECK(g_d.retired < 100u);
    }
    CHECK_EQ(g_d.r[1], 2u); /* 6, 5, and at 4 it is left */
    CHECK_EQ(g_d.r[2], 2u);
    CHECK_EQ(g_d.sp, 0u);
    CHECK_EQ(g_d.sr & 0x8000u, 0u);
    (void)steps(1u);
    CHECK_EQ(reg(DSP56001_X1), 0x123456u);
}

/* Section 5.3: the figures' examples. */
static void test_addressing(void)
{
    static const uint32_t k_bits[] = {3072u, 3584u, 3328u, 3840u, 3200u, 3712u};

    fresh(); /* figure 5-7: X1,X:(R2)+N2 */
    set(DSP56001_X1, 0xA5B4C6u);
    g_d.r[2] = 0x3200u;
    g_d.n[2] = 4u;
    CHECK_EQ64(one(0x454A00u, 0u), 2u);
    CHECK_EQ(mem(X, 0x3200u), 0xA5B4C6u);
    CHECK_EQ(g_d.r[2], 0x3204u);
    fresh(); /* 5-8: X:(R4)-N4,A0 */
    set_acc(0u, 0x0F74105A3FA6B0ull);
    g_d.r[4] = 0x7706u;
    g_d.n[4] = 3u;
    put(X, 0x7706u, 0x505050u);
    CHECK_EQ64(one(0x50C400u, 0u), 2u);
    CHECK_EQ64(acc(0u), 0x0F74105A505050ull);
    CHECK_EQ(g_d.r[4], 0x7703u);
    fresh(); /* 5-9: Y1,X:(R6+N6) */
    set(DSP56001_Y0 + 1u, 0x621009u);
    g_d.r[6] = 0x6000u;
    g_d.n[6] = 4u;
    CHECK_EQ64(one(0x476E00u, 0u), 4u);
    CHECK_EQ(mem(X, 0x6004u), 0x621009u);
    CHECK_EQ(g_d.r[6], 0x6000u);
    fresh(); /* 5-10: X:-(R5),B1 */
    set_acc(1u, 0x3BB62D04A554C0ull);
    g_d.r[5] = 0x3007u;
    put(X, 0x3007u, 0xABCDEFu);
    put(X, 0x3006u, 0x123456u);
    CHECK_EQ64(one(0x55FD00u, 0u), 4u);
    CHECK_EQ64(acc(1u), 0x3B123456A554C0ull);
    CHECK_EQ(g_d.r[5], 0x3006u);

    fresh(); /* 5-13: 21 places at 64, 15 on from 75, and the other way */
    g_d.m[2] = 20u;
    g_d.n[2] = 15u;
    g_d.r[2] = 75u;
    (void)one(0x444A00u, 0u);
    CHECK_EQ(g_d.r[2], 69u);
    (void)one(0x444200u, 0u);
    CHECK_EQ(g_d.r[2], 75u);
    g_d.r[2] = 84u; /* one past the end, and one before the start */
    (void)one(UP(2u), 0u);
    CHECK_EQ(g_d.r[2], 64u);
    (void)one(0x205200u, 0u);
    CHECK_EQ(g_d.r[2], 84u);
    g_d.n[2] = 64u; /* two buffers of 32 on */
    (void)one(0x204A00u, 0u);
    CHECK_EQ(g_d.r[2], 148u);
    g_d.m[0] = 5u; /* from outside its buffer: 6 + 0 - 5 - 1 */
    g_d.r[0] = 6u;
    g_d.n[0] = 0u;
    (void)one(0x204800u, 0u);
    CHECK_EQ(g_d.r[0], 0u);

    g_d.m[0] = 0x4000u; /* the largest there is but one: over its end */
    g_d.r[0] = 0x40u;
    g_d.n[0] = 0x3FF0u;
    (void)one(0x204800u, 0u);
    CHECK_EQ(g_d.r[0], 0x2Fu);
    g_d.m[0] = 0x8000u; /* a choice: what is reserved is a straight line */
    g_d.r[0] = 0x8000u;
    (void)one(UP(0u), 0u);
    CHECK_EQ(g_d.r[0], 0x8001u);

    fresh(); /* table 5-5: a transform of 1,024 points, bits reversed */
    g_d.m[3] = 0u;
    g_d.n[3] = 512u;
    g_d.r[3] = 3072u;
    for (uint32_t i = 0u; i < 6u; i++) {
        CHECK_EQ(g_d.r[3], k_bits[i]);
        (void)one(0x204B00u, 0u);
    }
}

/* The data sheet's appendices: rows of their three tables. */
static void test_tables(void)
{
    static const uint32_t k_rows[][3] = {
        {X, 0x100u, 0x7D7C00u}, {X, 0x101u, 0x797C00u}, {X, 0x10Fu, 0x417C00u},
        {X, 0x110u, 0x3E7C00u}, {X, 0x113u, 0x387C00u}, {X, 0x13Fu, 0x07BC00u},
        {X, 0x140u, 0x075C00u}, {X, 0x14Fu, 0x039C00u}, {X, 0x150u, 0x036C00u},
        {X, 0x154u, 0x02EC00u}, {X, 0x177u, 0x004000u}, {X, 0x17Eu, 0x000800u},
        {X, 0x17Fu, 0x000000u}, {X, 0x180u, 0x158000u}, {X, 0x182u, 0x178000u},
        {X, 0x187u, 0x128000u}, {X, 0x1C0u, 0x015800u}, {X, 0x1C2u, 0x017800u},
        {X, 0x1C7u, 0x012800u}, {Y, 0x100u, 0x000000u}, {Y, 0x101u, 0x03242Bu},
        {Y, 0x108u, 0x18F8B8u}, {Y, 0x13Fu, 0x7FF622u}, {Y, 0x140u, 0x7FFFFFu},
        {Y, 0x141u, 0x7FF622u}, {Y, 0x148u, 0x7D8A5Fu}, {Y, 0x180u, 0x000000u},
        {Y, 0x181u, 0xFCDBD5u}, {Y, 0x1C0u, 0x800000u}, {Y, 0x1FFu, 0xFCDBD5u},
    };

    fresh();
    put(X, 0x100u, 0x1111u);
    put(Y, 0x1FFu, 0x2222u);
    CHECK_EQ(mem(X, 0x100u), 0x1111u); /* behind DE the memory outside is there */
    (void)one(0x0004FAu, 0u);
    for (uint32_t i = 0u; i < sizeof(k_rows) / sizeof(k_rows[0]); i++) {
        CHECK_EQ(mem(k_rows[i][0], k_rows[i][1]), k_rows[i][2]);
    }
    /* and all of them by the laws they are of, a sine rounded to 23 bits and
     * the two of the telephone: worked out with Python's integers */
    for (uint32_t space = X; space <= Y; space++) {
        uint32_t sum = 0u;

        for (uint32_t i = 0u; i < 256u; i++) {
            sum = sum * 0x9E3779B1u + mem(space, 0x100u + i) + 1u;
        }
        CHECK_EQ(sum, (space == X) ? 0x5DA62900u : 0x582D85AFu);
    }
    put(X, 0x100u, 0x3333u); /* nowhere */
    CHECK_EQ(mem(X, 0x100u), 0x7D7C00u);
    (void)one(0x00FBBAu, 0u);
    CHECK_EQ(mem(X, 0x100u), 0x1111u);
    CHECK_EQ(mem(Y, 0x1FFu), 0x2222u);
}

/* What the bus outside costs: its wait states by space, and the second
 * access of a cycle. Chapter 9 and tables A-6 to A-14. */
static void test_bus_outside(void)
{
    fresh();
    (void)one(0x08F4BEu, 0x1234u); /* X 1, Y 2, P 3, the I/O 4 */
    CHECK_EQ(g_d.bcr, 0x1234u);
    g_d.r[0] = 0x2000u;
    g_d.r[4] = 0x2000u;
    CHECK_EQ64(one(0x44E000u, 0u), 2u + 1u); /* X:(R0),X0 */
    CHECK_EQ64(one(0x4CE000u, 0u), 2u + 2u);
    CHECK_EQ64(one(0x07E084u, 0u), 6u + 3u);
    CHECK_EQ64(one(0xF08000u, 0u), 2u + 1u + 2u + 2u); /* X: and Y: at once */
    g_d.r[4] = 0x20u;
    CHECK_EQ64(one(0xF08000u, 0u), 2u + 1u); /* one of them inside */
    g_d.r[4] = 0xFFC0u; /* the part of Y that is the I/O's */
    CHECK_EQ64(one(0x4CE400u, 0u), 2u + 4u);
    g_d.r[0] = 0xFFFFu; /* X's is on the chip */
    CHECK_EQ64(one(0x44E000u, 0u), 2u);
    CHECK_EQ64(one(0x44F000u, 0x2000u), 4u + 1u);
    put(P, 0x2000u, UP(1u));
    put(P, 0x2001u, 0x44F000u);
    put(P, 0x2002u, 0x2000u);
    put(P, 0x2003u, 0x44E000u);
    g_d.r[0] = 0x2000u;
    g_d.pc = 0x2000u;
    CHECK_EQ64(steps(1u), 2u + 3u);
    CHECK_EQ64(steps(1u), 4u + 6u + 1u + 2u); /* three accesses in two cycles */
    CHECK_EQ64(steps(1u), 2u + 3u + 1u + 2u);
    CHECK_EQ(g_d.r[1], 1u);

    /* X's last 64 are on the chip, answered or not, and no one before */
    fresh();
    g_d.bcr = 0x1000u;
    g_out[X][0x3FBFu] = 0x111111u;
    g_out[X][0x3FC0u] = 0x222222u;
    g_d.r[0] = 0xFFBFu;
    CHECK_EQ64(one(0x44E000u, 0u), 2u + 1u);
    CHECK_EQ(reg(DSP56001_X0), 0x111111u);
    g_d.r[0] = 0xFFC0u;
    CHECK_EQ64(one(0x44E000u, 0u), 2u);
    CHECK_EQ(reg(DSP56001_X0), 0u);
    CHECK_EQ64(one(0x446000u, 0u), 2u);
    CHECK_EQ(g_out[X][0x3FC0u], 0x222222u);
    CHECK_EQ(mem(X, 0xFFC0u), 0u);
    put(X, 0xFFC0u, 0x333333u);
    CHECK_EQ(g_out[X][0x3FC0u], 0x222222u);
    CHECK_EQ(mem(X, 0xFFBFu), 0x111111u);
}

/* An address register a move has written is not there for the next one's
 * address, and is for the one after. */
static void test_pipeline(void)
{
    fresh();
    put(X, 0x10u, 0x101010u);
    put(X, 0x20u, 0x202020u);
    g_d.r[0] = 0x10u;
    PROGRAM(BASE, 0x302000u, 0x44E000u, 0x45E000u, 0x204800u, 0x44E000u);
    (void)steps(3u);
    CHECK_EQ(reg(DSP56001_X0), 0x101010u);
    CHECK_EQ(reg(DSP56001_X1), 0x202020u);
    put(X, 0x25u, 0x252525u);
    g_d.n[0] = 5u;
    (void)steps(2u); /* what an address made is there at once */
    CHECK_EQ(reg(DSP56001_X0), 0x252525u);
}

/* ------------------------------------------------------------------ */
/* The host port: section 10.2                                         */
/* ------------------------------------------------------------------ */

static void to_peripheral(uint32_t a, uint32_t v)
{
    (void)one(0x08F480u | (a & 0x3Fu), v); /* MOVEP #v,X:<<a */
}

static uint32_t from_peripheral(uint32_t a)
{
    set(DSP56001_X0, 0xDEADu);
    (void)one(0x084400u | (a & 0x3Fu), 0u); /* MOVEP X:<<a,X0 */
    return reg(DSP56001_X0);
}

static void host(uint32_t r, uint32_t v)
{
    dsp56001_host_write(&g_d, r, (uint8_t)v);
}

static uint32_t from_host(uint32_t r)
{
    return dsp56001_host_read(&g_d, r);
}

static void host_word(uint32_t v)
{
    host(DSP56001_RXH, v >> 16);
    host(DSP56001_RXM, v >> 8);
    host(DSP56001_RXL, v);
}

static void test_host_words(void)
{
    fresh(); /* the pins are the port's only once PBC says so */
    CHECK_EQ(from_host(DSP56001_ISR), 0x06u);
    CHECK_EQ(from_host(DSP56001_CVR), 0x12u);
    CHECK_EQ(from_host(DSP56001_IVR), 0x0Fu);
    CHECK_EQ(from_host(DSP56001_NONE), 0u);
    host(DSP56001_ICR, 0x18u);
    host_word(0x123456u);
    CHECK_EQ(from_host(DSP56001_ICR), 0u);
    CHECK_EQ(from_peripheral(HSR), 2u);
    to_peripheral(PBC, 0xFFFFFFu);
    CHECK_EQ(from_peripheral(PBC), 1u);

    /* a word goes over with its low byte, and a second waits behind it */
    host(DSP56001_RXH, 0x12u);
    host(DSP56001_RXM, 0x34u);
    CHECK_EQ(from_host(DSP56001_ISR), 0x06u);
    CHECK_EQ(from_peripheral(HSR), 2u);
    host(DSP56001_RXL, 0x56u);
    CHECK_EQ(from_host(DSP56001_ISR), 0x02u); /* room, and yet not all gone */
    CHECK_EQ(from_peripheral(HSR), 3u);
    host_word(0x789ABCu);
    CHECK_EQ(from_host(DSP56001_ISR), 0u);
    CHECK_EQ(from_peripheral(HDATA), 0x123456u);
    CHECK_EQ(from_host(DSP56001_ISR), 0x02u);
    CHECK_EQ(from_peripheral(HSR), 3u);
    CHECK_EQ(from_peripheral(HDATA), 0x789ABCu);
    CHECK_EQ(from_host(DSP56001_ISR), 0x06u);
    CHECK_EQ(from_peripheral(HSR), 2u);
    CHECK_EQ(from_peripheral(HDATA), 0x789ABCu); /* the register stays */
    host(DSP56001_RXL, 0x11u); /* the other two are as they were */
    CHECK_EQ(from_peripheral(HDATA), 0x789A11u);

    /* and the other way */
    to_peripheral(HDATA, 0xFEDCBAu);
    CHECK_EQ(from_host(DSP56001_ISR), 0x07u);
    CHECK_EQ(from_peripheral(HSR), 2u);
    to_peripheral(HDATA, 0x987654u);
    CHECK_EQ(from_peripheral(HSR), 0u);
    CHECK_EQ(from_host(DSP56001_RXH), 0xFEu);
    CHECK_EQ(from_host(DSP56001_RXM), 0xDCu);
    CHECK_EQ(from_host(DSP56001_ISR), 0x07u);
    CHECK_EQ(from_peripheral(HSR), 0u);
    CHECK_EQ(from_host(DSP56001_RXL), 0xBAu);
    CHECK_EQ(from_host(DSP56001_ISR), 0x07u); /* the second one already */
    CHECK_EQ(from_peripheral(HSR), 2u);
    CHECK_EQ(from_host(DSP56001_RXH), 0x98u);
    CHECK_EQ(from_host(DSP56001_RXL), 0x54u);
    CHECK_EQ(from_host(DSP56001_ISR), 0x06u);
    CHECK_EQ(g_hreq.moved, 0u);

    /* the flags each way, and the bits that are not there */
    for (uint32_t i = 0u; i < 4u; i++) {
        host(DSP56001_ICR, i << 3 | 4u);
        CHECK_EQ(from_host(DSP56001_ICR), i << 3);
        to_peripheral(HCR, (3u - i) << 3 | 0xFFFFE0u);
        CHECK_EQ(from_peripheral(HCR), (3u - i) << 3);
        CHECK_EQ(from_peripheral(HSR), i << 3 | 2u);
        CHECK_EQ(from_host(DSP56001_ISR), (3u - i) << 3 | 6u);
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        host(DSP56001_ICR, i << 5);
        CHECK_EQ(from_host(DSP56001_ICR), i << 5);
        CHECK_EQ(from_peripheral(HSR), (i != 0u) ? 0x82u : 2u);
        CHECK_EQ(from_host(DSP56001_ISR), (i != 0u) ? 0x46u : 6u);
    }
    host(DSP56001_CVR, 0x7Fu);
    CHECK_EQ(from_host(DSP56001_CVR), 0x1Fu);
    CHECK_EQ(from_peripheral(HSR), 0x82u);
    host(DSP56001_CVR, 0x93u);
    CHECK_EQ(from_peripheral(HSR), 0x86u);
    host(DSP56001_CVR, 0x13u); /* it may take a command back */
    CHECK_EQ(from_peripheral(HSR), 0x82u);
    host(DSP56001_IVR, 0xA5u);
    CHECK_EQ(from_host(DSP56001_IVR), 0xA5u);
}

/* HREQ, table 10-2, and INIT, table 10-4. */
static void test_host_request(void)
{
    fresh();
    to_peripheral(PBC, 1u);
    host(DSP56001_ICR, 2u); /* TREQ, and there is room */
    CHECK(g_hreq.on);
    CHECK_EQ(from_host(DSP56001_ISR), 0x86u);
    host_word(1u);
    CHECK(g_hreq.on);
    CHECK_EQ(g_hreq.moved, 1u);
    host_word(2u);
    CHECK(!g_hreq.on);
    CHECK_EQ(from_host(DSP56001_ISR), 0u);
    host(DSP56001_ICR, 1u); /* RREQ, and nothing came */
    CHECK(!g_hreq.on);
    to_peripheral(HDATA, 3u);
    CHECK(g_hreq.on);
    CHECK_EQ(from_host(DSP56001_ISR), 0x81u);
    host(DSP56001_ICR, 2u);
    CHECK(!g_hreq.on);
    host(DSP56001_ICR, 3u); /* either */
    CHECK(g_hreq.on);
    CHECK_EQ(from_host(DSP56001_RXL), 3u);
    CHECK(!g_hreq.on);
    CHECK_EQ(from_peripheral(HDATA), 1u);
    CHECK(g_hreq.on);

    for (uint32_t i = 0u; i < 4u; i++) {
        fresh();
        to_peripheral(PBC, 1u);
        to_peripheral(HDATA, 5u);
        to_peripheral(HDATA, 6u);
        host_word(7u);
        host_word(8u);
        CHECK_EQ(from_host(DSP56001_ISR), 1u);
        CHECK_EQ(from_peripheral(HSR), 1u);
        host(DSP56001_ICR, 0x98u | i);
        CHECK_EQ(from_host(DSP56001_ICR), 0x18u | i);
        /* a channel the direction names is empty behind it */
        CHECK_EQ(from_host(DSP56001_ISR) & 7u,
                 ((i & 2u) != 0u ? 6u : 0u) | ((i & 1u) != 0u ? 0u : 1u));
        CHECK_EQ(from_peripheral(HSR),
                 0x18u | ((i & 2u) != 0u ? 0u : 1u) | ((i & 1u) != 0u ? 2u : 0u));
    }
}

/* Tables 10-1 and 10-5: the software reset, PBC's and STOP's. */
static void test_host_reset(void)
{
    for (uint32_t kind = 0u; kind < 4u; kind++) {
        fresh();
        to_peripheral(PBC, 1u);
        to_peripheral(HCR, 0x1Fu);
        to_peripheral(IPR, 0x0C00u);
        to_peripheral(HDATA, 5u);
        to_peripheral(HDATA, 6u);
        host_word(7u);
        host_word(8u);
        host(DSP56001_ICR, 0x5Bu);
        host(DSP56001_CVR, 0x85u);
        host(DSP56001_IVR, 0x40u);
        CHECK(g_hreq.on);
        if (kind == 0u) {
            CHECK_EQ64(one(RESET, 0u), 4u);
        } else if (kind == 1u) {
            to_peripheral(PBC, 0u);
        } else if (kind == 2u) {
            (void)one(STOP, 0u);
            CHECK_EQ(g_d.state, DSP56001_STOPPED);
        } else {
            dsp56001_reset(&g_d, true);
        }
        CHECK(!g_hreq.on);
        CHECK_EQ(from_host(DSP56001_ICR), 0u);
        CHECK_EQ(from_host(DSP56001_CVR), 0x12u);
        CHECK_EQ(g_d.hcr, (kind == 0u || kind == 3u) ? 0u : 0x1Fu);
        CHECK_EQ(from_host(DSP56001_ISR), (kind == 0u || kind == 3u) ? 6u : 0x1Eu);
        CHECK_EQ(from_host(DSP56001_IVR), (kind == 0u || kind == 3u) ? 0x0Fu : 0x40u);
        CHECK_EQ(g_d.ipr, (kind == 0u || kind == 3u) ? 0u : 0x0C00u);
        CHECK_EQ(g_d.pbc, (kind == 2u) ? 1u : 0u);
        CHECK(!g_d.hrdf);
        CHECK(g_d.htde);
        CHECK_EQ(g_d.hrx, 7u); /* no reset touches the data */
        CHECK_EQ(g_d.rx, 5u);
    }
}

/* ------------------------------------------------------------------ */
/* The serial port: section 11.3                                       */
/* ------------------------------------------------------------------ */

#define TFS 0x04u
#define RFS 0x08u
#define TUE 0x10u
#define ROE 0x20u
#define TDE 0x40u
#define RDF 0x80u

static void serial(uint32_t crb)
{
    /* 24 bits, and in network mode eight words */
    const uint32_t cra = ((crb & 0x0800u) != 0u) ? 0x6700u : 0x6000u;

    fresh();
    to_peripheral(PCC, 0x1F8u);
    to_peripheral(CRA, cra);
    to_peripheral(CRB, crb);
    CHECK_EQ(from_peripheral(CRA), cra);
    CHECK_EQ(from_peripheral(CRB), crb);
    CHECK_EQ(from_peripheral(SSISR), TDE);
}

static uint32_t sent(bool first)
{
    uint32_t word = 0xDEADBEEFu;

    return dsp56001_ssi_send(&g_d, &word, first) ? word : 0xFFFFFFFFu;
}
#define NOTHING 0xFFFFFFFFu

static void test_ssi_send(void)
{
    serial(0x1000u); /* a frame of one word */
    to_peripheral(SSIDATA, 0x123456u);
    CHECK_EQ(from_peripheral(SSISR), 0u);
    CHECK_EQ(sent(true), 0x123456u);
    CHECK_EQ(from_peripheral(SSISR), TDE | TFS);
    CHECK_EQ(sent(false), NOTHING);
    CHECK_EQ(from_peripheral(SSISR), TDE | TFS);
    CHECK_EQ(sent(true), 0x123456u); /* nothing new: the same again */
    CHECK_EQ(from_peripheral(SSISR), TDE | TUE | TFS);
    to_peripheral(SSIDATA, 0x222222u);
    CHECK_EQ(g_d.ssisr, TFS); /* the status had been read: it is cleared */
    CHECK_EQ(sent(true), 0x222222u);
    CHECK_EQ(sent(true), 0x222222u);
    CHECK_EQ(g_d.ssisr, TDE | TUE | TFS);
    to_peripheral(SSIDATA, 0x333333u); /* this time it had not */
    CHECK_EQ(g_d.ssisr, TUE | TFS);
    CHECK_EQ(from_peripheral(SSISR), TUE | TFS);
    to_peripheral(SSISR, 0u); /* the time slot register clears it as well */
    CHECK_EQ(g_d.ssisr, TFS);
    CHECK_EQ(sent(true), NOTHING);
    CHECK_EQ(g_d.ssisr, TDE | TFS);
    to_peripheral(SSIDATA, 0x444444u);
    CHECK_EQ(sent(true), 0x444444u);

    serial(0x1800u); /* a network of several slots */
    to_peripheral(SSIDATA, 1u);
    CHECK_EQ(sent(true), 1u);
    CHECK_EQ(g_d.ssisr, TDE | TFS);
    to_peripheral(SSIDATA, 2u);
    CHECK_EQ(sent(false), 2u);
    CHECK_EQ(g_d.ssisr, TDE);
    to_peripheral(SSISR, 0u);
    CHECK_EQ(sent(false), NOTHING);
    CHECK_EQ(g_d.ssisr, TDE);
    to_peripheral(CRB, 0x0800u); /* TE off at once, on with a frame */
    to_peripheral(SSIDATA, 3u);
    CHECK_EQ(sent(false), NOTHING);
    to_peripheral(CRB, 0x1800u);
    CHECK_EQ(sent(false), NOTHING);
    CHECK_EQ(g_d.ssisr, 0u);
    CHECK_EQ(sent(true), 3u);
    to_peripheral(PCC, 0x0F8u); /* no pin for it, and it goes on */
    to_peripheral(SSIDATA, 4u);
    CHECK_EQ(sent(false), NOTHING);
    CHECK_EQ(g_d.ssisr, TDE);
    to_peripheral(PCC, 0x007u); /* the port reset by itself */
    CHECK_EQ(g_d.crb, 0x1800u);
    CHECK_EQ(sent(true), NOTHING);
    CHECK_EQ(g_d.ssisr, TDE);

    static const uint32_t k_kept[4] = {0xABCDEFu & 0xFF0000u, 0xABC000u, 0xABCD00u, 0xABCDEFu};
    for (uint32_t i = 0u; i < 4u; i++) {
        serial(0x3000u);
        to_peripheral(CRA, i << 13);
        to_peripheral(SSIDATA, 0xABCDEFu);
        CHECK_EQ(sent(true), k_kept[i]);
        dsp56001_ssi_receive(&g_d, 0xABCDEFu, true);
        CHECK_EQ(from_peripheral(SSIDATA), k_kept[i]);
    }
}

static void test_ssi_receive(void)
{
    serial(0x2000u);
    dsp56001_ssi_receive(&g_d, 0x111111u, true);
    CHECK_EQ(from_peripheral(SSISR), RDF | TDE | RFS);
    dsp56001_ssi_receive(&g_d, 0x222222u, false); /* not one of its */
    CHECK_EQ(g_d.ssisr, RDF | TDE | RFS);
    dsp56001_ssi_receive(&g_d, 0x333333u, true);
    CHECK_EQ(g_d.ssisr, RDF | ROE | TDE | RFS);
    g_d.roe_seen = false;
    CHECK_EQ(from_peripheral(SSIDATA), 0x111111u); /* and that one is lost */
    CHECK_EQ(g_d.ssisr, ROE | TDE | RFS);
    dsp56001_ssi_receive(&g_d, 0x444444u, true);
    CHECK_EQ(from_peripheral(SSISR), RDF | ROE | TDE | RFS);
    CHECK_EQ(from_peripheral(SSIDATA), 0x444444u);
    CHECK_EQ(g_d.ssisr, TDE | RFS);

    serial(0x2800u);
    dsp56001_ssi_receive(&g_d, 1u, true);
    CHECK_EQ(from_peripheral(SSIDATA), 1u);
    dsp56001_ssi_receive(&g_d, 2u, false);
    CHECK_EQ(g_d.ssisr, RDF | TDE);
    CHECK_EQ(from_peripheral(SSIDATA), 2u);
    to_peripheral(CRB, 0x0800u); /* RE: off behind the word, on at a frame */
    dsp56001_ssi_receive(&g_d, 3u, false);
    CHECK_EQ(from_peripheral(SSIDATA), 3u);
    dsp56001_ssi_receive(&g_d, 4u, false);
    CHECK_EQ(g_d.ssisr, TDE);
    to_peripheral(CRB, 0x2800u);
    dsp56001_ssi_receive(&g_d, 5u, false);
    CHECK_EQ(g_d.ssisr, TDE);
    dsp56001_ssi_receive(&g_d, 6u, true);
    CHECK_EQ(g_d.ssisr, RDF | TDE | RFS);
    dsp56001_ssi_receive(&g_d, 7u, true);
    (void)one(STOP, 0u);
    CHECK_EQ(g_d.ssisr, TDE);
    CHECK_EQ(g_d.crb, 0x2800u);

    serial(0x2000u);
    to_peripheral(PCC, 0x178u); /* no pin */
    dsp56001_ssi_receive(&g_d, 1u, true);
    CHECK_EQ(g_d.ssisr, TDE);
}

/* Whatever a word left behind, a reset of the port forgets: the frame it is
 * in, a slot to be skipped, a status that has been read. */
static void test_ssi_reset(void)
{
    for (uint32_t way = 0u; way < 4u; way++) {
        serial(0x3800u);
        to_peripheral(SSIDATA, 0x123456u);
        (void)sent(true);
        (void)sent(false);
        dsp56001_ssi_receive(&g_d, 1u, true);
        dsp56001_ssi_receive(&g_d, 2u, false);
        CHECK_EQ(from_peripheral(SSISR), RDF | TDE | ROE | TUE);
        g_d.tx_skip = true;
        if (way == 0u) {
            to_peripheral(PCC, 7u);
        } else if (way == 1u) {
            (void)one(RESET, 0u);
        } else if (way == 2u) {
            (void)one(STOP, 0u);
            g_d.state = DSP56001_RUNNING;
        } else {
            dsp56001_reset(&g_d, true);
            dsp56001_reset(&g_d, false);
            g_d.pc = BASE;
        }
        CHECK_EQ(g_d.ssisr, TDE);
        to_peripheral(PCC, 0x1F8u);
        to_peripheral(CRA, 0x6700u);
        to_peripheral(CRB, 0x3800u);
        CHECK_EQ(sent(false), NOTHING);
        dsp56001_ssi_receive(&g_d, 3u, false);
        CHECK_EQ(g_d.ssisr, TDE);
        CHECK_EQ(sent(true), 0x123456u);
        dsp56001_ssi_receive(&g_d, 4u, true);
        dsp56001_ssi_receive(&g_d, 5u, false);
        CHECK_EQ(g_d.ssisr, RDF | TDE | TUE | ROE | TFS);
        to_peripheral(SSIDATA, 6u); /* neither flag was seen */
        CHECK_EQ(from_peripheral(SSIDATA), 4u);
        CHECK_EQ(g_d.ssisr, TUE | ROE | TFS);
    }

    serial(0x3000u); /* a status read before the flag was up is no matter */
    CHECK_EQ(from_peripheral(SSISR), TDE);
    (void)sent(true);
    dsp56001_ssi_receive(&g_d, 1u, true);
    dsp56001_ssi_receive(&g_d, 2u, true);
    to_peripheral(SSIDATA, 3u);
    CHECK_EQ(from_peripheral(SSIDATA), 1u);
    CHECK_EQ(g_d.ssisr, ROE | TUE | RFS | TFS);
    CHECK_EQ(from_peripheral(SSISR), ROE | TUE | RFS | TFS);
    to_peripheral(SSIDATA, 4u); /* and one read is good for one time */
    CHECK_EQ(from_peripheral(SSIDATA), 1u);
    CHECK_EQ(g_d.ssisr, RFS | TFS);
    (void)sent(true);
    (void)sent(true);
    dsp56001_ssi_receive(&g_d, 5u, true);
    dsp56001_ssi_receive(&g_d, 6u, true);
    to_peripheral(SSIDATA, 7u);
    CHECK_EQ(from_peripheral(SSIDATA), 5u);
    CHECK_EQ(g_d.ssisr, ROE | TUE | RFS | TFS);

    serial(0x0800u); /* RE is off: a frame's first word goes by as well */
    dsp56001_ssi_receive(&g_d, 1u, true);
    dsp56001_ssi_receive(&g_d, 2u, false);
    CHECK_EQ(g_d.ssisr, TDE);
}

/* The other registers of the peripherals: what is kept of each, what the
 * pins make of ports B and C, and what a RESET leaves of them. */
static void test_other_registers(void)
{
    static const struct {
        uint32_t a, bits;
    } k_kept[] = {
        {0xFFE0u, 1u},      {0xFFE1u, 0x1FFu},  {0xFFE2u, 0x7FFFu}, {0xFFE3u, 0x1FFu},
        {0xFFE8u, 0x1Fu},   {0xFFECu, 0xFFFFu}, {0xFFEDu, 0xFFFFu}, {0xFFF0u, 0xFFFFu},
        {0xFFF2u, 0xFFFFu}, {0xFFFEu, 0xFFFFu}, {0xFFFFu, 0xFC3Fu},
    };

    fresh();
    for (uint32_t i = 0u; i < sizeof(k_kept) / sizeof(k_kept[0]); i++) {
        CHECK_EQ(from_peripheral(k_kept[i].a), 0u);
        to_peripheral(k_kept[i].a, 0x5A5A5Au);
        CHECK_EQ(from_peripheral(k_kept[i].a), 0x5A5A5Au & k_kept[i].bits);
        to_peripheral(k_kept[i].a, 0xA5A5A5u);
        CHECK_EQ(from_peripheral(k_kept[i].a), 0xA5A5A5u & k_kept[i].bits);
    }
    (void)one(RESET, 0u);
    for (uint32_t i = 0u; i < sizeof(k_kept) / sizeof(k_kept[0]); i++) {
        /* the bus's is no peripheral */
        CHECK_EQ(from_peripheral(k_kept[i].a), (k_kept[i].a == BCR) ? 0xA5A5u : 0u);
    }
    to_peripheral(BCR, 0u);

    to_peripheral(0xFFE2u, 0x0FF0u); /* B: an input has nothing on it */
    to_peripheral(0xFFE4u, 0xFFFFFFu);
    CHECK_EQ(from_peripheral(0xFFE4u), 0x0FF0u);
    to_peripheral(0xFFE2u, 0x7FFFu);
    CHECK_EQ(from_peripheral(0xFFE4u), 0x7FFFu);
    g_d.pc_pins = 0x155u; /* C: the pins, and what is put out */
    to_peripheral(PCDDR, 0x0F0u);
    to_peripheral(PCD, 0xFFFEA5u);
    CHECK_EQ(from_peripheral(PCD), 0x1A5u);
    to_peripheral(PCDDR, 0x1FFu);
    CHECK_EQ(from_peripheral(PCD), 0x0A5u);
    to_peripheral(PCDDR, 0u);
    CHECK_EQ(from_peripheral(PCD), 0x155u);
    (void)one(RESET, 0u);
    to_peripheral(0xFFE2u, 0x7FFFu);
    to_peripheral(PCDDR, 0x1FFu);
    CHECK_EQ(from_peripheral(0xFFE4u), 0u);
    CHECK_EQ(from_peripheral(PCD), 0u);

    CHECK_EQ(from_peripheral(0xFFF1u), 3u); /* SCI: all sent, nothing there */
    for (uint32_t a = 0xFFC0u; a < 0x10000u; a++) {
        if (a < 0xFFE0u || a == 0xFFE6u || a == 0xFFE7u || a == 0xFFEAu ||
            (a > 0xFFF2u && a < BCR)) {
            to_peripheral(a, 0xFFFFFFu);
            CHECK_EQ(from_peripheral(a), 0u);
        }
    }
}

/* A frame has as many words as the program said, one to 32, and what is on
 * the line after them goes by. */
static void test_ssi_frame(void)
{
    static const uint8_t k_words[] = {1u, 2u, 3u, 8u, 32u};

    for (uint32_t i = 0u; i < sizeof(k_words); i++) {
        serial(0x3800u);
        to_peripheral(CRA, 0x6000u | (k_words[i] - 1u) << 8);
        for (uint32_t frame = 0u; frame < 3u; frame++) {
            for (uint32_t slot = 0u; slot < 40u; slot++) {
                const uint32_t w = 0x10000u * frame + slot + 1u;
                const bool ours = slot < k_words[i];

                to_peripheral(SSIDATA, w);
                CHECK_EQ(sent(slot == 0u), ours ? w : NOTHING);
                CHECK_EQ((g_d.ssisr & TDE) != 0u, ours);
                dsp56001_ssi_receive(&g_d, w, slot == 0u);
                CHECK_EQ((g_d.ssisr & RDF) != 0u, ours);
                CHECK_EQ(g_d.ssisr & ROE, 0u);
                if (ours) {
                    CHECK_EQ(from_peripheral(SSIDATA), w);
                }
            }
        }
        /* in the normal mode it is a pause that is so many words long */
        serial(0x3000u);
        to_peripheral(CRA, 0x6000u | (k_words[i] - 1u) << 8);
        for (uint32_t slot = 0u; slot < 80u; slot++) {
            const bool ours = slot % 40u == 0u;

            to_peripheral(SSIDATA, slot + 1u);
            CHECK_EQ(sent(ours), ours ? slot + 1u : NOTHING);
            dsp56001_ssi_receive(&g_d, slot + 1u, ours);
            CHECK_EQ((g_d.ssisr & RDF) != 0u, ours);
            if (ours) {
                CHECK_EQ(from_peripheral(SSIDATA), slot + 1u);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Interrupts: section 8.2                                             */
/* ------------------------------------------------------------------ */

/* Every vector counts itself in X: from 80, its two words being BCHG's
 * neighbour: MOVEP does not reach there, so each is a (Rn)+ of its own. */
static void counters(uint32_t a, uint32_t r)
{
    put(P, a, UP(r));
    put(P, a + 1u, NOP);
}

/* A program of nothing but (R1)+. */
static void idle(void)
{
    for (uint32_t i = BASE; i < 0x200u; i++) {
        put(P, i, UP(1u));
    }
}

static void test_fast_interrupts(void)
{
    fresh(); /* a word of the host's into a buffer: MOVEP X:HRX,X:(R7)+ */
    idle();
    put(P, 0x20u, 0x085FABu);
    put(P, 0x21u, UP(2u));
    to_peripheral(PBC, 1u);
    to_peripheral(HCR, 1u);
    to_peripheral(IPR, 0x0C00u);
    idle();
    g_d.sr = 0x0C5Fu; /* its flags are nobody's to touch */
    g_d.pc = BASE;
    (void)steps(8u);
    CHECK_EQ(g_d.r[1], 8u);
    host_word(0xABCDEFu);
    CHECK_EQ64(steps(1u), 4u + 2u + 2u); /* its own two, and the next one */
    CHECK_EQ(mem(X, 0u), 0xABCDEFu);
    CHECK_EQ(g_d.r[2], 1u);
    CHECK_EQ(g_d.r[1], 9u);
    CHECK_EQ(g_d.pc, BASE + 9u);
    CHECK_EQ(g_d.sp, 0u);
    CHECK_EQ(g_d.sr, 0x0C5Fu);
    CHECK_EQ64(g_d.retired, 3u + 8u + 3u);
    (void)steps(10u);
    CHECK_EQ(g_d.r[2], 1u);

    fresh(); /* asked for all the time: two of every six, figure 8-7 */
    to_peripheral(HCR, 2u);
    to_peripheral(IPR, 0x0C00u);
    idle();
    put(P, 0x22u, UP(2u));
    put(P, 0x23u, UP(3u));
    g_d.sr = 0u;
    g_d.pc = BASE;
    for (uint32_t i = 1u; i <= 20u; i++) {
        (void)steps(1u);
        CHECK_EQ(g_d.r[2], i);
        CHECK_EQ(g_d.r[3], i);
        (void)steps(3u);
        CHECK_EQ(g_d.r[2], i);
        CHECK_EQ(g_d.r[1], 4u * i);
    }
    put(P, 0x22u, 0x0AA821u); /* one of two words: BCLR and a JCLR over it */
    put(P, 0x22u, 0x45F400u);
    put(P, 0x23u, 0x5A5A5Au);
    (void)steps(1u);
    CHECK_EQ(reg(DSP56001_X1), 0x5A5A5Au);
    CHECK_EQ(g_d.r[3], 20u);
    CHECK_EQ(g_d.r[1], 81u);

    fresh(); /* not inside a REP, nor between it and what it repeats */
    to_peripheral(PBC, 1u);
    to_peripheral(HCR, 1u);
    to_peripheral(IPR, 0x0C00u);
    put(P, 0x20u, 0x085FABu);
    PROGRAM(BASE, REP(3u), UP(1u), UP(3u));
    g_d.sr = 0u;
    g_d.pc = BASE;
    (void)steps(1u);
    host_word(1u);
    (void)steps(3u);
    CHECK_EQ(g_d.r[1], 3u);
    CHECK_EQ(g_d.r[7], 0u);
    (void)steps(1u);
    CHECK_EQ(g_d.r[7], 1u);
    CHECK_EQ(g_d.r[3], 1u);
}

/* Whatever makes an interrupt possible is noticed when it does, by a program
 * that has been running and was asked nothing of late. */
static void test_what_asks(void)
{
    for (uint32_t what = 0u; what < 6u; what++) {
        const uint32_t at = (what == 1u || what == 5u) ? 0x22u
                            : (what == 2u)             ? 0x0Cu
                                                       : 0x10u;

        fresh();
        to_peripheral(PCC, 0x1F8u);
        to_peripheral(IPR, (what == 5u) ? 0u : 0x3C00u);
        if (what == 0u || what == 3u) { /* nothing to be sent yet */
            to_peripheral(SSIDATA, 0x010000u);
            to_peripheral(CRB, 0x5000u);
        } else if (what == 2u) {
            to_peripheral(CRB, 0xA000u);
        } else if (what == 5u) {
            to_peripheral(HCR, 2u);
        }
        for (uint32_t i = 0u; i < 0x40u; i += 2u) {
            counters(i, 2u);
        }
        counters(at, 3u);
        idle();
        set(DSP56001_SR, 0u);
        g_d.pc = BASE;
        (void)steps(12u);
        CHECK_EQ(g_d.r[2], 0u);
        CHECK_EQ(g_d.r[3], 0u);
        if (what == 0u) {
            CHECK_EQ(sent(true), 0x010000u);
        } else if (what == 1u) {
            to_peripheral(HCR, 2u);
        } else if (what == 2u) {
            dsp56001_ssi_receive(&g_d, 1u, true);
        } else if (what == 3u) {
            to_peripheral(PCC, 0u); /* empty once more */
        } else if (what == 4u) {
            to_peripheral(CRB, 0x4000u);
        } else {
            to_peripheral(IPR, 0x0C00u);
        }
        CHECK_EQ(g_d.r[3], 0u);
        (void)steps(1u);
        CHECK_EQ(g_d.r[2], 0u);
        CHECK_EQ(g_d.r[3], 1u);
    }
}

/* What an interrupt breaks into finds what it was about as it was. */
static void test_between(void)
{
    fresh();
    to_peripheral(PBC, 1u);
    to_peripheral(HCR, 4u);
    to_peripheral(IPR, 0x0C00u);
    put(X, 0x10u, 0x101010u);
    put(X, 0x20u, 0x202020u);
    put(P, 0x24u, NOP);
    put(P, 0x25u, 0x45E000u); /* X:(R0),X1: two behind the program's move */
    PROGRAM(BASE + 0x10u, 0x302000u, 0x44E000u, JSR(0x100u));
    put(P, 0x100u, RTS);
    g_d.sr = 0x0100u;
    g_d.r[0] = 0x10u;
    g_d.pc = BASE + 0x10u;
    (void)steps(1u);
    host(DSP56001_CVR, 0x92u);
    (void)steps(1u);
    CHECK_EQ(reg(DSP56001_X1), 0x202020u);
    CHECK_EQ(reg(DSP56001_X0), 0x202020u);
    (void)steps(1u); /* a JSR is the program's again */
    CHECK_EQ(g_d.sr, 0x0100u);
    CHECK_EQ(g_d.ssh[1], BASE + 0x13u);
    put(P, 0x24u, 0x311000u); /* MOVE #$10,R1 */
    put(P, 0x25u, 0x45E100u); /* and in the second: not there yet */
    g_d.r[1] = 0x20u;
    host(DSP56001_CVR, 0x92u);
    (void)steps(4u); /* three of the program's come first */
    CHECK_EQ(g_d.r[1], 0x10u);
    CHECK_EQ(reg(DSP56001_X1), 0x202020u);
}

/* Table 8-4's levels against the mask, and table 8-6's order. */
static void test_interrupt_order(void)
{
    /* sources by priority: command, host in, host out, serial in with an
     * overrun or without, serial out with an underrun or without */
    static const uint8_t k_at[7] = {0x24u, 0x20u, 0x22u, 0x0Eu, 0x0Cu, 0x12u, 0x10u};

    for (uint32_t level = 0u; level < 4u; level++) {
        for (uint32_t mask = 0u; mask < 4u; mask++) {
            fresh();
            to_peripheral(HCR, 2u);
            to_peripheral(IPR, level << 10);
            counters(0x22u, 2u);
            idle();
            g_d.sr = (uint16_t)(mask << 8);
            g_d.pc = BASE;
            (void)steps(6u);
            CHECK_EQ(g_d.r[2], (level > mask) ? 2u : 0u);
            fresh();
            to_peripheral(CRB, 0x4000u);
            to_peripheral(IPR, level << 12);
            counters(0x10u, 2u);
            idle();
            g_d.sr = (uint16_t)(mask << 8);
            g_d.pc = BASE;
            (void)steps(6u);
            CHECK_EQ(g_d.r[2], (level > mask) ? 2u : 0u);
        }
    }
    for (uint32_t which = 0u; which < 128u; which++) {
        /* one bit a source; serial in and out have one of two each */
        for (uint32_t above = 0u; above < 3u; above++) {
            uint32_t first = 7u;
            const bool in = (which & 0x18u) != 0u;
            const bool out = (which & 0x60u) != 0u;

            if ((which & 0x18u) == 0x18u || (which & 0x60u) == 0x60u) {
                continue;
            }
            fresh();
            to_peripheral(PBC, 1u);
            to_peripheral(PCC, 0x1F8u);
            for (uint32_t i = 0u; i < 7u; i++) {
                counters(k_at[i], i);
            }
            host(DSP56001_CVR, 0x80u | 0x24u >> 1);
            host_word(1u);
            dsp56001_ssi_receive(&g_d, 1u, true); /* refused: RE is off */
            g_d.ssisr = (uint8_t)(0xC0u | ((which & 8u) != 0u ? 0x20u : 0u) |
                                  ((which & 0x20u) != 0u ? 0x10u : 0u));
            to_peripheral(HCR, ((which & 1u) << 2) | ((which >> 1) & 1u) | (which >> 1 & 2u));
            to_peripheral(CRB, (in ? 0x8000u : 0u) | (out ? 0x4000u : 0u));
            idle();
            /* the same level, or one of the two higher */
            to_peripheral(IPR, (above == 0u) ? 0x2800u : (above == 1u) ? 0x2C00u : 0x3800u);
            g_d.pc = BASE;
            g_d.r[1] = 0u;
            for (uint32_t i = 0u; i < 7u && first == 7u; i++) {
                const uint32_t at = (above == 2u) ? (i + 3u) % 7u : i;

                first = ((which >> at & 1u) != 0u) ? at : 7u;
            }
            g_d.sr = 0u;
            (void)steps(1u);
            for (uint32_t i = 0u; i < 7u; i++) {
                CHECK_EQ(g_d.r[i], (i == 1u ? 1u : 0u) + (i == first ? 1u : 0u));
            }
            /* only a command is over by being taken */
            CHECK_EQ(from_host(DSP56001_CVR), (first == 0u) ? 0x12u : 0x92u);
        }
    }
    fresh(); /* a command goes to any even place of the first 64 */
    to_peripheral(PBC, 1u);
    to_peripheral(HCR, 4u);
    to_peripheral(IPR, 0x0400u);
    idle();
    g_d.sr = 0u;
    g_d.pc = BASE;
    for (uint32_t i = 0u; i < 32u; i++) {
        put(P, 2u * i, 0x320000u | (i + 1u) << 8);
        put(P, 2u * i + 1u, NOP);
        host(DSP56001_CVR, 0x80u | i);
        (void)steps(5u);
        CHECK_EQ(g_d.r[2], i + 1u);
        CHECK_EQ(from_host(DSP56001_CVR), i);
    }
}

/* A JSR in either word makes a long one, with the program's status on the
 * stack: 8.2.4's five points. */
static void test_long_interrupts(void)
{
    for (uint32_t slot = 0u; slot < 2u; slot++) {
        for (uint32_t level = 1u; level < 4u; level++) {
            fresh();
            to_peripheral(PBC, 1u);
            to_peripheral(HCR, 4u);
            to_peripheral(IPR, level << 10);
            idle();
            put(P, 0x24u, UP(4u));
            put(P, 0x25u, UP(5u));
            put(P, 0x24u + slot, JSR(0x100u));
            PROGRAM(0x100u, UP(2u), UP(2u), RTI);
            g_d.sr = 0x8C2Bu;
            g_d.la = 0x1FFu;
            g_d.lc = 9u;
            g_d.pc = BASE;
            host(DSP56001_CVR, 0x92u);
            CHECK_EQ64(steps(1u), 2u * slot + 4u + 2u);
            CHECK_EQ(g_d.r[4], slot);
            CHECK_EQ(g_d.r[5], 0u);
            CHECK_EQ(g_d.pc, 0x101u);
            CHECK_EQ(g_d.sp, 1u);
            CHECK_EQ(g_d.ssh[1], BASE);
            CHECK_EQ(g_d.ssl[1], 0x8C2Bu);
            CHECK_EQ(g_d.sr, 0x002Bu | level << 8);
            CHECK_EQ64(steps(2u), 6u);
            CHECK_EQ(g_d.pc, BASE);
            CHECK_EQ(g_d.sr, 0x8C2Bu);
            CHECK_EQ(g_d.sp, 0u);
        }
    }
    fresh(); /* one in the program is a jump: nothing of that */
    PROGRAM(BASE, JSR(0x100u));
    g_d.sr = 0x8C2Bu;
    g_d.la = 0x1FFu;
    CHECK_EQ64(steps(1u), 4u);
    CHECK_EQ(g_d.sr, 0x8C2Bu);
    CHECK_EQ(g_d.ssh[1], BASE + 1u);
    PROGRAM(0x100u, RTS);
    g_d.sr = 0x0300u;
    CHECK_EQ64(steps(1u), 4u);
    CHECK_EQ(g_d.pc, BASE + 1u);
    CHECK_EQ(g_d.sr, 0x0300u);
}

static void test_traps(void)
{
    /* SWI, a word that is no instruction, and the stack's end */
    fresh();
    PROGRAM(BASE, UP(1u), SWI, UP(1u));
    put(P, 6u, JSR(0x100u));
    put(P, 0x100u, RTI);
    CHECK_EQ64(steps(2u), 10u);
    CHECK_EQ64(steps(1u), 4u + 4u);
    CHECK_EQ(g_d.ssh[1], BASE + 2u);
    CHECK_EQ(g_d.pc, BASE + 2u);

    static const uint32_t k_none[] = {ILLEGAL, 0x000001u, 0x018000u, 0x020080u, 0x040000u,
                                      0x068000u, 0x0AC0C0u, 0x0C1000u, 0x0000FBu,
                                      0x06C440u, 0x06C460u};
    for (uint32_t i = 0u; i < sizeof(k_none) / sizeof(k_none[0]); i++) {
        fresh();
        PROGRAM(BASE, UP(1u), k_none[i], UP(1u));
        put(P, 0x3Eu, JSR(0x100u));
        put(P, 0x100u, UP(2u));
        g_d.sr = 0x0123u;
        CHECK_EQ64(steps(2u), 2u + 8u);
        (void)steps(1u);
        CHECK_EQ(g_d.r[2], 1u);
        CHECK_EQ(g_d.ssh[1], BASE + 1u); /* the word itself: 8.2.1.2 */
        CHECK_EQ(g_d.ssl[1], 0x0123u);
        CHECK_EQ(g_d.sr, 0x0323u); /* above every other level */
    }

    fresh(); /* repeated, it is over before it is heard */
    PROGRAM(BASE, REP(3u), ILLEGAL, UP(1u));
    put(P, 0x3Eu, JSR(0x100u));
    put(P, 0x100u, UP(2u));
    (void)steps(4u);
    CHECK_EQ(g_d.r[2], 0u);
    (void)steps(1u);
    CHECK_EQ(g_d.r[2], 1u);
    CHECK_EQ(g_d.ssh[1], BASE + 2u);
    fresh(); /* and one of an interrupt's two is that one's */
    to_peripheral(PBC, 1u);
    to_peripheral(HCR, 4u);
    to_peripheral(IPR, 0x0C00u);
    idle();
    put(P, 0x24u, ILLEGAL);
    put(P, 0x25u, UP(5u));
    counters(0x3Eu, 4u);
    g_d.sr = 0u;
    g_d.pc = BASE;
    g_d.r[1] = 0u;
    host(DSP56001_CVR, 0x92u);
    (void)steps(1u);
    CHECK_EQ(g_d.r[5], 1u);
    CHECK_EQ(g_d.r[4], 0u);
    CHECK_EQ(g_d.r[1], 1u);
    CHECK_EQ(g_d.pc, BASE + 1u);
    (void)steps(1u);
    CHECK_EQ(g_d.r[4], 1u);
    CHECK_EQ(g_d.r[5], 1u);
    CHECK_EQ(g_d.pc, BASE + 2u);

    fresh(); /* fifteen fit; the sixteenth is one too many */
    put(P, 2u, UP(2u));
    PROGRAM(BASE, JSR(BASE), JSR(BASE));
    (void)steps(15u);
    CHECK_EQ(g_d.sp, 15u);
    CHECK_EQ(g_d.traps, 0u);
    (void)steps(1u);
    CHECK_EQ(g_d.sp, 0x10u);
    put(P, BASE, UP(1u));
    (void)steps(1u);
    CHECK_EQ(g_d.r[2], 1u);
    fresh(); /* and one back too many, which the other bit tells */
    put(P, 2u, UP(2u));
    put(P, 0u, UP(1u));
    PROGRAM(BASE, RTS);
    (void)steps(1u);
    CHECK_EQ(g_d.sp, 0x3Fu);
    (void)steps(1u);
    CHECK_EQ(g_d.r[2], 1u);

    fresh(); /* all four at once, in table 8-6's order */
    idle();
    counters(0x3Eu, 2u);
    counters(0x02u, 3u);
    counters(0x04u, 4u);
    counters(0x06u, 5u);
    g_d.traps = 15u;
    g_d.look = true;
    for (uint32_t i = 1u; i < 5u; i++) {
        (void)steps(1u);
        for (uint32_t j = 1u; j < 5u; j++) {
            CHECK_EQ(g_d.r[1u + j], (j <= i) ? 1u : 0u);
        }
    }
}

/* T: 8.2.2.3. A trap behind every instruction, a REP and what it repeats
 * being one, and nothing else is heard meanwhile. */
static void test_trace(void)
{
    fresh();
    to_peripheral(HCR, 2u);
    to_peripheral(IPR, 0x0C00u);
    put(P, 4u, JSR(0x100u));
    PROGRAM(0x100u, UP(2u), RTI);
    counters(0x22u, 3u);
    counters(0x06u, 4u);
    PROGRAM(BASE, UP(1u), REP(5u), UP(1u), SWI, UP(1u), UP(1u));
    g_d.sr = 0x2000u;
    g_d.pc = BASE;
    CHECK_EQ64(steps(1u), 2u + 6u);
    CHECK_EQ64(steps(1u), 4u + 2u); /* the trap's jump, and its first */
    CHECK_EQ(g_d.sr, 0x0300u);
    CHECK_EQ(g_d.ssh[1], BASE + 1u);
    CHECK_EQ(g_d.ssl[1], 0x2000u);
    (void)steps(1u);
    CHECK_EQ(g_d.sr, 0x2000u);
    CHECK_EQ64(steps(6u), 4u + 5u * 2u + 6u);
    CHECK_EQ(g_d.r[1], 6u);
    CHECK_EQ(g_d.r[2], 1u);
    (void)steps(2u);
    CHECK_EQ(g_d.ssh[1], BASE + 3u);
    CHECK_EQ(g_d.r[2], 2u);
    CHECK_EQ64(steps(1u), 8u + 6u); /* SWI, and it is not heard */
    (void)steps(3u);
    CHECK_EQ(g_d.r[2], 3u);
    CHECK_EQ(g_d.r[1], 7u);
    CHECK_EQ(g_d.r[3], 0u);
    CHECK_EQ(g_d.r[4], 0u);
}

static void test_wait_and_stop(void)
{
    fresh();
    to_peripheral(PBC, 1u);
    to_peripheral(HCR, 4u);
    to_peripheral(IPR, 0x0400u);
    counters(0x24u, 2u);
    PROGRAM(BASE + 0x20u, WAIT, UP(1u), STOP, UP(1u));
    g_d.sr = 0u;
    g_d.pc = BASE + 0x20u;
    CHECK_EQ64(steps(1u), 16u);
    CHECK_EQ(g_d.state, DSP56001_WAITING);
    dsp56001_run(&g_d, g_d.cycles + 1001u);
    CHECK_EQ(g_d.state, DSP56001_WAITING);
    CHECK_EQ(g_d.r[1], 0u);
    host(DSP56001_CVR, 0x92u);
    CHECK_EQ64(steps(1u), 6u);
    CHECK_EQ(g_d.state, DSP56001_RUNNING);
    CHECK_EQ(g_d.r[1], 1u);
    CHECK_EQ(g_d.r[2], 1u);

    /* one that was there already ends it at once, spaced out or not */
    g_d.pc = BASE + 0x20u;
    host(DSP56001_CVR, 0x92u);
    g_d.sr = 0x0300u;
    (void)steps(1u);
    CHECK_EQ(g_d.state, DSP56001_WAITING);
    (void)steps(1u);
    CHECK_EQ(g_d.state, DSP56001_WAITING); /* masked */
    set(DSP56001_SR, 0u);
    g_d.hold = 3u;
    (void)steps(1u);
    CHECK_EQ(g_d.r[2], 2u);

    g_d.pc = BASE + 0x22u; /* STOP: only a reset, or the pin it has not */
    (void)steps(1u);
    CHECK_EQ(g_d.state, DSP56001_STOPPED);
    host(DSP56001_CVR, 0x92u);
    dsp56001_run(&g_d, g_d.cycles + 500u);
    CHECK_EQ(g_d.state, DSP56001_STOPPED);
    CHECK_EQ(g_d.r[1], 2u);
    CHECK_EQ(g_d.r[2], 2u);
}

/* ------------------------------------------------------------------ */
/* Resets, the bootstrap, and time                                     */
/* ------------------------------------------------------------------ */

static void test_reset(void)
{
    static const uint16_t k_pc[4] = {0u, 0u, 0xE000u, 0u};

    for (uint32_t mode = 0u; mode < 4u; mode++) {
        fresh();
        g_d.r[3] = 0x33u;
        g_d.n[3] = 0x44u;
        g_d.m[3] = 7u;
        g_d.la = 0x55u;
        set_acc(0u, 0x66u);
        put(X, 3u, 0x77u);
        g_d.sp = 5u;
        g_d.sr = 0x8FFFu;
        g_d.traps = 8u;
        g_d.ipr = 0xFC00u;
        g_d.repeat = true;
        g_d.mode = (uint8_t)mode;
        dsp56001_reset(&g_d, true);
        dsp56001_run(&g_d, g_d.cycles + 100u);
        CHECK_EQ(g_d.state, DSP56001_STOPPED);
        dsp56001_reset(&g_d, false);
        CHECK_EQ(g_d.state, (mode == 1u) ? DSP56001_BOOTING : DSP56001_RUNNING);
        CHECK_EQ(g_d.pc, k_pc[mode]);
        CHECK_EQ(g_d.omr, mode);
        CHECK_EQ(g_d.sr, 0x0300u);
        CHECK_EQ(g_d.sp, 0u);
        CHECK_EQ(g_d.traps, 0u);
        CHECK(!g_d.repeat);
        CHECK_EQ(g_d.ipr, 0u);
        CHECK_EQ(g_d.bcr, 0xFFFFu);
        for (uint32_t i = 0u; i < 8u; i++) {
            CHECK_EQ(g_d.m[i], 0xFFFFu);
        }
        CHECK_EQ(g_d.r[3], 0x33u); /* and what a reset leaves alone */
        CHECK_EQ(g_d.n[3], 0x44u);
        CHECK_EQ(g_d.la, 0x55u);
        CHECK_EQ64(acc(0u), 0x66u);
        CHECK_EQ(mem(X, 3u), 0x77u);
    }
    fresh(); /* mode 3 has all of P: outside, and the others not */
    g_d.p[BASE] = UP(1u);
    g_out[P][BASE] = UP(2u);
    (void)steps(1u);
    CHECK_EQ(g_d.r[1], 1u);
    set(DSP56001_OMR, 3u);
    g_d.pc = BASE;
    (void)steps(1u);
    CHECK_EQ(g_d.r[2], 1u);
}

/* The bootstrap ROM as its listing has it, `at` where it is run here. */
static uint32_t rom(uint32_t at)
{
    const uint32_t k_rom[] = {
        0x62F400u,      0x00FFE9u,      0x61F400u,      0x00C000u,      0x300000u,
        0x07E18Cu,      0x200037u,      0x0E0009u + at, 0x0040F9u,      0x060082u,
        0x00001Bu + at, 0x0E6012u + at, 0x060380u,      0x000010u + at, 0x07D98Au,
        0x0608A0u,      0x200022u,      0x0C001Bu + at, 0x0AA020u,      0x0AA983u,
        0x000017u + at, 0x00008Cu,      0x0C001Cu + at, 0x0A6280u,      0x000013u + at,
        0x54F000u,      0x00FFEBu,      0x07588Cu,      0x0502BAu,      0x0000B9u,
        0x0C0000u};

    program(at, k_rom, sizeof(k_rom) / sizeof(k_rom[0]));
    return (uint32_t)(sizeof(k_rom) / sizeof(k_rom[0]));
}

static uint32_t boot_word(uint32_t i)
{
    return (i * 0x9E3779B1u ^ i << 5) & 0xFFFFFFu;
}

/* So many words by the host, and its flag if that is not all: until the
 * program they are is next. Returns the periods from the first word on. */
static uint64_t upload(uint32_t words, uint32_t rom_at)
{
    uint64_t from = 0u;

    fresh();
    if (rom_at != 0u) {
        g_out[P][0] = 0x7FFFFFu; /* P:$C000, whose top bit chooses the host */
        CHECK_EQ(rom(rom_at), 31u);
        g_d.pc = (uint16_t)rom_at;
        g_d.bcr = 0u;
        (void)steps(10u); /* as far as the port's being one */
        CHECK_EQ(g_d.pbc, 1u);
    } else {
        g_d.mode = 1u;
        dsp56001_reset(&g_d, true);
        dsp56001_reset(&g_d, false);
        dsp56001_run(&g_d, 5000u);
        CHECK_EQ(g_d.state, DSP56001_BOOTING);
        g_d.bcr = 0u;
    }
    for (uint32_t i = 0u; i < words; i++) {
        CHECK((from_host(DSP56001_ISR) & 2u) != 0u);
        host_word(boot_word(i));
        if (i == 0u) {
            from = g_d.cycles;
        }
        while ((from_host(DSP56001_ISR) & 4u) == 0u) {
            (void)steps(1u);
        }
    }
    if (words < 512u) {
        host(DSP56001_ICR, 0x08u);
    }
    while (g_d.pc != 0u || g_d.state != DSP56001_RUNNING) {
        (void)steps(1u);
        CHECK(g_d.cycles < 100000u);
        if (g_d.cycles >= 100000u) {
            break;
        }
    }
    return g_d.cycles - from;
}

static void test_bootstrap(void)
{
    static const uint16_t k_words[] = {512u, 1u, 37u, 511u};

    for (uint32_t i = 0u; i < 4u; i++) {
        dsp56001_t by_rom;
        uint64_t took[2];

        took[0] = upload(k_words[i], 0x400u);
        by_rom = g_d;
        took[1] = upload(k_words[i], 0u);
        for (uint32_t j = 0u; j < 512u; j++) {
            CHECK_EQ(g_d.p[j], (j < k_words[i]) ? boot_word(j) : 0u);
            CHECK_EQ(by_rom.p[j], g_d.p[j]);
        }
        CHECK_EQ(g_d.r[0], k_words[i]);
        CHECK_EQ(by_rom.r[0], g_d.r[0]);
        CHECK_EQ(by_rom.r[1], g_d.r[1]);
        CHECK_EQ(by_rom.r[2], g_d.r[2]);
        CHECK_EQ64(by_rom.acc[0] >> 24, g_d.acc[0] >> 24);
        CHECK_EQ(by_rom.sr, g_d.sr);
        CHECK_EQ(by_rom.omr, g_d.omr);
        CHECK_EQ(g_d.omr, 2u);
        CHECK_EQ(g_d.sr, 0x0300u);
        CHECK_EQ(by_rom.sp, g_d.sp);
        CHECK_EQ(by_rom.pbc, g_d.pbc);
        /* where in its loop the ROM is when a word comes is its affair */
        if (took[0] > took[1] + 30u || took[1] > took[0] + 30u) {
            CHECK_EQ64(took[1], took[0]);
        }
    }
    /* and what was loaded runs, a second time from the program */
    (void)upload(3u, 0u);
    PROGRAM(0u, UP(1u), UP(1u), 0x0501BAu, UP(1u));
    (void)steps(3u);
    CHECK_EQ(g_d.state, DSP56001_BOOTING);
    CHECK_EQ(g_d.r[0], 0u);
    CHECK_EQ(g_d.r[1], 0xC000u);
    g_d.sr |= 0x5Fu;
    host(DSP56001_ICR, 2u); /* told of room, for one word and the next */
    host_word(UP(2u));
    host_word(UP(3u));
    CHECK(!g_hreq.on);
    (void)steps(1u);
    CHECK(g_hreq.on);
    (void)steps(1u);
    CHECK_EQ(g_d.p[0], UP(2u));
    CHECK_EQ(g_d.p[1], UP(3u));
    host(DSP56001_ICR, 8u);
    while (g_d.state == DSP56001_BOOTING) {
        (void)steps(1u);
    }
    CHECK_EQ(g_d.sr, 0x0300u);
    (void)steps(1u);
    CHECK_EQ(g_d.r[2], 0xFFEAu);
}

/* A loop on itself is passed over at once, and that shows nowhere: the same
 * as an instruction at a time, to the period, whatever it is. */
static void test_waiting_loops(void)
{
    static const struct {
        uint32_t op, ext;
        uint32_t r0;
        bool skipped;
    } k_loop[] = {
        {JMP(BASE), 0u, BASE, true},
        {0x0E0000u | BASE, 0u, BASE, true}, /* JCC */
        {0x0AE0A0u, 0u, BASE, true}, /* JCC (R0) */
        {0x0AC080u, 0u, BASE, false}, /* JMP (R0)-N0 */
        {0x0AC880u, 0u, BASE, false}, /* (R0)+N0 */
        {0x0AD080u, 0u, BASE, false}, /* (R0)- */
        {0x0AD880u, 0u, BASE, false}, /* (R0)+ */
        {0x0AE080u, 0u, BASE, true}, /* (R0) */
        {0x0AE880u, 0u, BASE - 1u, true}, /* (R0+N0) */
        {0x0AF080u, BASE, BASE, true}, /* it, in two words */
        {0x0AF880u, 0u, BASE + 1u, false}, /* -(R0) */
        {0x0AA980u, BASE, BASE, true}, /* JCLR #0,X:<<HSR */
        {0x0A1080u, BASE, BASE, true}, /* X:<$10 */
        {0x0A4080u, BASE, BASE, false}, /* X:(R0)-N0 */
        {0x0A4880u, BASE, BASE, false}, /* X:(R0)+N0 */
        {0x0A5080u, BASE, BASE, false}, /* X:(R0)- */
        {0x0A5880u, BASE, BASE, false}, /* X:(R0)+ */
        {0x0A6080u, BASE, BASE, true}, /* X:(R0) */
        {0x0A6880u, BASE, BASE, false}, /* X:(R0+N0), which could be */
        {0x0A7880u, BASE, BASE, false}, /* X:-(R0) */
        {0x0AAB80u, BASE, BASE, false}, /* X:<<HDATA, which it empties */
        {0x0AAF80u, BASE, BASE, true}, /* X:<<SSIDATA, which has none */
        {0x0AC440u, BASE, BASE, false},
    };

    /* a round is left alone, or broken into, or has two words of the host's */
    for (uint32_t i = 0u; i < sizeof(k_loop) / sizeof(k_loop[0]); i++) {
        for (uint32_t odd = 0u; odd < 27u; odd++) {
            const uint32_t round = odd / 9u;
            dsp56001_t slow;
            uint64_t until;

            fresh();
            to_peripheral(PBC, 1u);
            to_peripheral(PCC, 0x1F8u);
            to_peripheral(CRB, 0x2000u);
            dsp56001_ssi_receive(&g_d, 2u, true);
            dsp56001_ssi_receive(&g_d, 4u, true);
            PROGRAM(BASE, k_loop[i].op, k_loop[i].ext, UP(1u), JMP(BASE));
            if (round == 1u) {
                to_peripheral(HCR, 2u);
                to_peripheral(IPR, 0x0C00u);
                counters(0x22u, 2u);
                PROGRAM(BASE, k_loop[i].op, k_loop[i].ext, UP(1u), JMP(BASE));
                set(DSP56001_SR, 0u);
            } else if (round == 2u) {
                host_word(2u);
                host_word(4u);
            }
            g_d.pc = BASE;
            g_d.r[0] = (uint16_t)k_loop[i].r0;
            g_d.n[0] = 1u;
            until = g_d.cycles + 3000u + odd % 9u;
            slow = g_d;
            dsp56001_run(&g_d, until);
            while (slow.cycles < until) {
                dsp56001_run(&slow, slow.cycles + 1u);
            }
            CHECK_EQ64(g_d.cycles, slow.cycles);
            CHECK_EQ64(g_d.retired, slow.retired);
            CHECK_EQ(g_d.pc, slow.pc);
            slow.until = g_d.until; /* asked for by smaller steps */
            CHECK_EQ(memcmp(&g_d, &slow, sizeof(slow)), 0);
            if (odd == 0u && k_loop[i].skipped) { /* 16 seconds of its time */
                const clock_t was = clock();

                dsp56001_run(&g_d, g_d.cycles + 0x20000000u);
                CHECK(clock() - was < CLOCKS_PER_SEC / 4);
            }
        }
    }
    fresh(); /* it ends with what it waits for */
    to_peripheral(PBC, 1u);
    PROGRAM(BASE, 0x0AA980u, BASE, UP(1u), JMP(BASE + 3u));
    g_d.pc = BASE;
    dsp56001_run(&g_d, 1000u);
    CHECK_EQ(g_d.pc, BASE);
    CHECK_EQ(g_d.r[1], 0u);
    host_word(1u);
    dsp56001_run(&g_d, 1020u);
    CHECK_EQ(g_d.r[1], 1u);
    CHECK_EQ(g_d.pc, BASE + 3u);

    fresh(); /* and where port C is given over, for the machine to look */
    PROGRAM(BASE, UP(1u), 0x08F4A1u, 0x0001F8u, UP(2u), JMP(BASE + 4u));
    g_d.pc = BASE;
    dsp56001_run(&g_d, 1000u);
    CHECK_EQ(g_d.pc, BASE + 3u);
    CHECK_EQ(g_d.pcc, 0x1F8u);
    CHECK_EQ(g_d.r[1], 1u);
    CHECK(g_d.cycles < 40u);
    dsp56001_run(&g_d, 1000u);
    CHECK_EQ(g_d.r[2], 1u);
    CHECK(g_d.cycles >= 1000u && g_d.cycles < 1010u);
}

/* The machine's own look at it moves nothing. */
static void test_from_outside(void)
{
    fresh();
    for (uint32_t c = DSP56001_X0; c <= DSP56001_LC; c++) {
        const bool none = (c >= 0x28u && c < DSP56001_SR);
        const bool two = c == DSP56001_A || c == DSP56001_B;
        const uint32_t v = (c < 0x10u) ? 0x345678u : 0x5678u;

        if (none || two || c == DSP56001_SSH) {
            continue;
        }
        set(DSP56001_SP, 3u);
        set(c, v);
        CHECK_EQ(reg(c), (c == DSP56001_A2 || c == DSP56001_B2) ? 0x78u
                         : (c == DSP56001_SR)                   ? (0x5678u & DSP56001_SR_BITS)
                         : (c == DSP56001_OMR)                  ? 0x40u
                         : (c == DSP56001_SP)                   ? 0x38u
                                                                : v);
    }
    set(DSP56001_SP, 2u);
    g_d.ssh[2] = 0x1212u;
    CHECK_EQ(reg(DSP56001_SSH), 0x1212u);
    CHECK_EQ(g_d.sp, 2u);
    g_d.hrdf = true;
    CHECK_EQ(mem(X, HDATA), 0u);
    CHECK(g_d.hrdf);
    put(X, PBC, 1u);
    CHECK_EQ(g_d.pbc, 0u);
    CHECK_EQ(g_d.bus, 0u);
    CHECK_EQ(g_d.waits, 0u);

    set(DSP56001_R0, 0x10u); /* no program's move: it is there at once */
    put(X, 0x10u, 0x101010u);
    (void)one(0x44E000u, 0u);
    CHECK_EQ(reg(DSP56001_X0), 0x101010u);

    put(X, 0x4123u, 0xFF123456u); /* over its mask, and 24 bits */
    CHECK_EQ(mem(X, 0x123u), 0x123456u);
    CHECK_EQ(mem(X, 0x8123u), 0x123456u);
    g_d.outside[Y] = NULL;
    put(Y, 0x123u, 1u);
    CHECK_EQ(mem(Y, 0x123u), 0u);
}

void test_dsp56001(void)
{
    test_examples_alu();
    test_examples_mul();
    test_examples_moves();
    test_examples_long();
    test_carries();
    test_division();
    test_repeats();
    test_loops();
    test_addressing();
    test_tables();
    test_bus_outside();
    test_pipeline();
    test_host_words();
    test_host_request();
    test_host_reset();
    test_ssi_send();
    test_ssi_receive();
    test_ssi_frame();
    test_ssi_reset();
    test_other_registers();
    test_fast_interrupts();
    test_what_asks();
    test_between();
    test_interrupt_order();
    test_long_interrupts();
    test_traps();
    test_trace();
    test_wait_and_stop();
    test_reset();
    test_bootstrap();
    test_waiting_loops();
    test_from_outside();
}
