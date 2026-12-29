/* SPDX-License-Identifier: Apache-2.0 */
/*
 * spe2dsp.c - SPE 2.1 as DSP and picture code uses it, checked and timed.
 *
 * What the e200z760n3 has over the e200z759n3: bytes, dot products of a
 * whole doubleword, complex products, the doubleword accumulator taken
 * four halfwords at a time, compares into a mask, permutes, and loads
 * that move their own index -- on by an offset, round a buffer, or by its
 * bits reversed. Nine kernels in spe2dsp_kernels.S use them so: a FIR
 * over a ring, a motion search's sum of absolute differences at any byte,
 * colour to grey, brightness with saturation and limits, complex products
 * in Q15, a 64-bit dot product, a search by a compare's record form, a
 * bit-reversed reorder, and a permute.
 *
 * tests/ppc-check/spe2.py asks every instruction for its answer; this
 * asks for a program's: in loops, translated, with what the accesses
 * refuse, where the translator's helper has to leave the block.
 *
 * Checked after the first iteration and after the last, each against C.
 */

typedef unsigned int u32;
typedef int s32;
typedef unsigned long long u64;
typedef long long s64;
typedef short s16;
typedef unsigned short u16;
typedef unsigned char u8;

#ifndef ITERATIONS
#define ITERATIONS 1000
#endif

#define UART (*(volatile unsigned char *)0x10000000u)
#define N 16u /* doublewords */

#define ESR_PUO 0x00040000u
#define ESR_ST 0x00800000u
#define ESR_SPE 0x00000080u

void spe_enable(void);
void spe_align_on(void);
extern volatile u32 spe_align_seen[4];

void s2_cfir(const s16 *ring, const s16 *h, u32 ctl, u32 start, u32 n, s64 *out);
u32 s2_sad(const u8 *cur, const u8 *ref, u32 stride);
void s2_grey(u8 *y, const u8 *rgbx, u32 n, const u8 coef[8]);
void s2_bright(u8 *y, const u8 *x, u32 n, const u8 k[4][8]);
void s2_cmul(s16 *y, const s16 *x, const s16 *w, u32 n);
void s2_dot32(const s32 *a, const s32 *b, u32 n, s64 *out);
u32 s2_above(const u8 *x, u32 n, const u8 *threshold);
void s2_bitrev(u32 *y, const u32 *x, u32 n, u32 ctl);
void s2_perm(u8 *y, const u8 *x, u32 n, const u8 by[8]);
void s2_mx_ld(const void *base, u32 ctl, u32 index, u32 out[4]);
void s2_mx_st(void *base, u32 ctl, u32 index, u32 out[4]);
void s2_program_on(void);
extern char s2_mx_ld_pc[], s2_mx_st_pc[];

static void pc_(char c)
{
    UART = (unsigned char)c;
}

static void ps_(const char *s)
{
    while (*s != '\0') {
        pc_(*s++);
    }
}

static void phex(u32 v)
{
    for (int i = 7; i >= 0; i--) {
        pc_("0123456789abcdef"[(v >> (4 * i)) & 15u]);
    }
}

static u32 g_checks, g_fail;

static void check(const char *name, u32 i, u32 got, u32 want)
{
    g_checks++;
    if (got != want) {
        g_fail++;
        ps_("FAIL ");
        ps_(name);
        pc_(' ');
        phex(i);
        ps_(" got ");
        phex(got);
        ps_(" want ");
        phex(want);
        pc_('\n');
    }
}

static u32 g_seed = 0x5BE21000u;

static u32 rnd(void)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed;
}

/* One in four an extreme, so that the sums saturate and -1 meets -1. */
static s16 half(void)
{
    const u32 r = rnd();

    switch (r & 7u) {
    case 0u:
        return (s16)0x8000;
    case 1u:
        return 0x7FFF;
    default:
        return (s16)(r >> 16);
    }
}

#define ALIGNED __attribute__((aligned(8)))
#define W 24u /* the picture's width; the search looks at 16 places */
#define ABOVE 200u

static s16 ring[4u * N] ALIGNED;
static s16 taps[4u * N] ALIGNED;
static s16 x16[4u * N] ALIGNED;
static s16 w16[4u * N] ALIGNED;
static s16 y16[4u * N] ALIGNED;
static s32 wa[2u * N] ALIGNED;
static s32 wb[2u * N] ALIGNED;
static u8 rgbx[32u * N] ALIGNED;
static u8 grey[8u * N] ALIGNED;
static u8 bright[8u * N] ALIGNED;
static u8 swapped[8u * N] ALIGNED;
static u8 picture[W * 12u] ALIGNED;
static u8 block[64] ALIGNED;
static u32 rev_in[2u * N] ALIGNED;
static u32 rev_out[2u * N] ALIGNED;
static s64 fir[3], dot;
static u32 sad[16], found[3];

static const u8 k_coef[8] ALIGNED = {77, 150, 29, 0, 77, 150, 29, 0};
static const u8 k_bright[4][8] ALIGNED = {{70, 70, 70, 70, 70, 70, 70, 70},
                                          {30, 30, 30, 30, 30, 30, 30, 30},
                                          {20, 20, 20, 20, 20, 20, 20, 20},
                                          {220, 220, 220, 220, 220, 220, 220, 220}};
/* Two words' bytes the other way round, and one byte each of the two
 * constants a selector past them gives: 00 and FF. */
static const u8 k_by[8] ALIGNED = {3, 2, 1, 0, 7, 0x08, 0x80, 4};
static const u8 k_above[3] = {ABOVE, 254, 255};

/* The circular control words: on by a doubleword, back by one, and on by
 * three of them, round all of the ring. */
#define CIRC(off) (0x80000000u | (((u32)(off) & 0xFFu) << 16) | (8u * N - 1u))
static const u32 k_ctl[3] = {CIRC(8), CIRC(-8), CIRC(24)};
static const u32 k_step[3] = {1u, N - 1u, 3u};

static void run(void)
{
    for (u32 k = 0u; k < 3u; k++) {
        s2_cfir(ring, taps, k_ctl[k], 8u * (5u + k), N, &fir[k]);
    }
    for (u32 k = 0u; k < 16u; k++) {
        sad[k] = s2_sad(block, &picture[(k / 4u) * W + (k % 4u) * 5u + 1u], W);
    }
    s2_grey(grey, rgbx, N, k_coef);
    s2_bright(bright, grey, N, k_bright);
    s2_cmul(y16, x16, w16, N);
    s2_dot32(wa, wb, N, &dot);
    for (u32 k = 0u; k < 3u; k++) {
        found[k] = s2_above(rgbx, 4u * N, &k_above[k]);
    }
    s2_bitrev(rev_out, rev_in, N, 0xA0000000u | (8u * (N - 1u)));
    s2_perm(swapped, bright, N, k_by);
}

static s16 sat16(s32 v)
{
    return (s16)((v > 0x7FFF) ? 0x7FFF : (v < -0x8000) ? -0x8000 : v);
}

static u32 clamp(s32 v, s32 lo, s32 hi)
{
    return (u32)((v < lo) ? lo : (v > hi) ? hi : v);
}

static void check_all(void)
{
    s64 s;

    for (u32 k = 0u; k < 3u; k++) {
        s = 0;
        for (u32 i = 0u; i < 4u * N; i++) {
            const u32 dw = (5u + k + (i / 4u) * k_step[k]) % N;

            s += (s64)((s32)ring[4u * dw + i % 4u] * (s32)taps[i]);
        }
        check("cfir-high", k, (u32)((u64)fir[k] >> 32), (u32)((u64)s >> 32));
        check("cfir-low", k, (u32)fir[k], (u32)s);
    }
    for (u32 k = 0u; k < 16u; k++) {
        const u8 *const ref = &picture[(k / 4u) * W + (k % 4u) * 5u + 1u];
        u32 want = 0u;

        for (u32 i = 0u; i < 64u; i++) {
            const s32 d = (s32)block[i] - (s32)ref[(i / 8u) * W + i % 8u];

            want += (u32)((d < 0) ? -d : d);
        }
        check("sad", k, sad[k], want);
    }
    for (u32 i = 0u; i < 8u * N; i++) {
        const u8 *const p = &rgbx[4u * i];
        const u32 g = (77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8;
        const u32 b = clamp((s32)clamp((s32)clamp((s32)g + 70, 0, 255) - 30, 0, 255), 20, 220);

        check("grey", i, grey[i], g);
        check("bright", i, bright[i], b);
    }
    for (u32 i = 0u; i < 8u * N; i++) {
        const u32 by = k_by[i % 8u];

        check("perm", i, swapped[i],
              (by < 8u) ? bright[(i & ~7u) + by] : ((by & 0x80u) != 0u) ? 0xFFu : 0u);
    }
    for (u32 i = 0u; i < 2u * N; i++) {
        const s32 a = x16[2u * i];
        const s32 b = x16[2u * i + 1u];
        const s32 c = w16[2u * i];
        const s32 d = w16[2u * i + 1u];

        /* The sums are words, and wrap: twice -1.0 squared does. */
        check("cmul-re", i, (u16)y16[2u * i],
              (u16)sat16((s32)((u32)(a * c) - (u32)(b * d)) >> 15));
        check("cmul-im", i, (u16)y16[2u * i + 1u],
              (u16)sat16((s32)((u32)(a * d) + (u32)(b * c)) >> 15));
    }
    s = 0;
    for (u32 i = 0u; i < 2u * N; i++) {
        s = (s64)((u64)s + (u64)((s64)wa[i] * wb[i]));
    }
    check("dot-high", 0u, (u32)((u64)dot >> 32), (u32)((u64)s >> 32));
    check("dot-low", 0u, (u32)dot, (u32)s);
    for (u32 k = 0u; k < 3u; k++) {
        u32 i = 0u;

        while (i < 32u * N && rgbx[i] <= k_above[k]) {
            i++;
        }
        check("above", k, found[k], i / 8u);
    }
    for (u32 i = 0u; i < N; i++) {
        u32 r = 0u;

        for (u32 b = 1u, t = N / 2u; b < N; b <<= 1, t >>= 1) {
            r |= ((i & b) != 0u) ? t : 0u;
        }
        check("bitrev", i, rev_out[2u * i], rev_in[2u * r]);
        check("bitrev-low", i, rev_out[2u * i + 1u], rev_in[2u * r + 1u]);
    }
}

static u32 box[16] ALIGNED;

static void box_fill(void)
{
    for (u32 i = 0u; i < 16u; i++) {
        box[i] = 0xB0C50000u + 0x0101u * i;
    }
}

/*
 * One access of the modify mode, refused: the interrupt once, at it, with
 * its address and its cause, and nothing done -- the register all ones,
 * rA where it was and the memory as it was.
 */
static void refused(u32 k, u32 st, u32 base, u32 ctl, u32 index, u32 esr)
{
    const u32 seen = spe_align_seen[0];
    const u32 dear = spe_align_seen[2];
    u32 out[4] ALIGNED;

    if (st != 0u) {
        s2_mx_st((void *)base, ctl, index, out);
    } else {
        s2_mx_ld((const void *)base, ctl, index, out);
    }
    check("refused", k, spe_align_seen[0] - seen, 1u);
    check("refused-pc", k, spe_align_seen[1],
          (st != 0u) ? (u32)s2_mx_st_pc : (u32)s2_mx_ld_pc);
    /* A program interrupt leaves DEAR as the last access left it. */
    check("refused-dear", k, spe_align_seen[2], (esr == ESR_PUO) ? dear : base + index);
    check("refused-esr", k, spe_align_seen[3],
          (esr == ESR_PUO) ? esr : (esr | ((st != 0u) ? ESR_ST : 0u)));
    check("refused-rd", k, out[0] & out[1], 0xFFFFFFFFu);
    check("refused-ctl", k, out[2], ctl);
    check("refused-index", k, out[3], index);
    for (u32 i = 0u; i < 16u; i++) {
        check("refused-memory", (k << 8) | i, box[i], 0xB0C50000u + 0x0101u * i);
    }
}

/* And made: the doubleword at index 10, and where the index goes. */
static void made(u32 mode, u32 st)
{
    const u32 base = (u32)box;
    const u32 ctl = (mode << 28) | 0x0008003Fu;
    const u32 seen = spe_align_seen[0];
    u32 out[4] ALIGNED;

    if (st != 0u) {
        s2_mx_st(box, ctl, 0x10u, out);
        check("made-st", mode, box[4] & box[5], 0xFFFFFFFFu);
        check("made-around", mode, box[3] ^ box[6],
              (0xB0C50000u + 0x0303u) ^ (0xB0C50000u + 0x0606u));
        box_fill();
    } else {
        s2_mx_ld(box, ctl, 0x10u, out);
        check("made-high", mode, out[0], box[4]);
        check("made-low", mode, out[1], box[5]);
    }
    check("made-ctl", mode, out[2], ctl);
    check("made-index", mode, out[3],
          (mode == 0u) ? base + 0x10u : (mode == 8u) ? 0x18u : 0x30u);
    check("made-none", mode, spe_align_seen[0], seen);
}

/*
 * The modes in turn, twice: the ones that are, first, so that the pair of
 * accesses is translated before it is refused.
 */
static void check_modes(void)
{
    const u32 base = (u32)box;

    box_fill();
    for (u32 round = 0u; round < 2u; round++) {
        for (u32 st = 0u; st < 2u; st++) {
            made(0u, st);
            made(8u, st);
            made(10u, st);
            for (u32 mode = 1u; mode < 16u; mode++) {
                if (mode != 8u && mode != 10u) {
                    refused(mode, st, base, (mode << 28) | 0x0008003Fu, 0x10u, ESR_PUO);
                }
            }
            /* A ring off a doubleword, and one that is no number of them. */
            refused(0x20u, st, base + 4u, 0x8008003Fu, 0x0Cu, ESR_SPE);
            refused(0x21u, st, base, 0x8008003Bu, 0x10u, ESR_SPE);
            /* An access off a word, in the two modes with no such rule. */
            refused(0x22u, st, base, 0xA008003Fu, 0x12u, ESR_SPE);
            refused(0x23u, st, base + 2u, 0u, 0x10u, ESR_SPE);
        }
    }
}

typedef void edge_t(u32 at, u32 *out);
edge_t s2_ld_d, s2_ld_w, s2_ld_h, s2_ld_b, s2_ld_du, s2_ld_wu, s2_ld_hu, s2_ld_bu;
edge_t s2_st_d, s2_st_w, s2_st_h, s2_st_b, s2_st_du, s2_st_wu, s2_st_hu, s2_st_bu;

static edge_t *const k_edge[2][8] = {
    {s2_ld_d, s2_ld_w, s2_ld_h, s2_ld_b, s2_ld_du, s2_ld_wu, s2_ld_hu, s2_ld_bu},
    {s2_st_d, s2_st_w, s2_st_h, s2_st_b, s2_st_du, s2_st_wu, s2_st_hu, s2_st_bu},
};

/* Form f of eight bytes at ea, which is past the RAM's end or is not. */
static void edge(u32 f, u32 st, u32 ea, u32 end)
{
    static const u8 k_new[8] ALIGNED = {0x1A, 0x2B, 0x3C, 0x4D, 0x5E, 0x6F, 0x70, 0x81};
    const u32 bytes = ((f & 3u) == 3u) ? 1u : 0u;
    const u32 align = ((ea & 3u) != 0u && bytes == 0u) ? 1u : 0u;
    const u32 past = (align == 0u && end != 0u && end - ea < 8u) ? 1u : 0u;
    const u32 seen = spe_align_seen[0];
    const u32 k = (f << 8) | (st << 4) | (ea & 7u) | ((end != 0u) ? 0x1000u : 0u);
    /* The word of the RAM's last, or 16 bytes of the box round the eight. */
    const volatile u8 *const m = (const volatile u8 *)((end != 0u) ? end - 8u : (u32)box);
    const u32 n = (end != 0u) ? 8u : 64u;
    u8 was[64];
    u32 out[4] ALIGNED;

    for (u32 i = 0u; i < n; i++) {
        was[i] = m[i];
    }
    for (u32 i = 0u; i < 8u; i++) {
        ((u8 *)out)[i] = k_new[i];
    }
    k_edge[st][f](ea - 8u, out);
    check("edge-refused", k, spe_align_seen[0] - seen, align + past);
    if (align + past != 0u) {
        check("edge-dear", k, spe_align_seen[2], (past != 0u) ? end : ea);
        check("edge-esr", k, spe_align_seen[3], ESR_SPE | ((st != 0u) ? ESR_ST : 0u));
    }
    /* rA has the address, of the forms that leave it, and only then. */
    check("edge-ra", k, out[2], (f >= 4u && align + past == 0u) ? ea : ea - 8u);
    for (u32 i = 0u; i < 8u && st == 0u; i++) {
        check("edge-byte", k | (i << 16), ((u8 *)out)[i],
              (align + past != 0u) ? 0xFFu : was[ea - (u32)m + i]);
    }
    for (u32 i = 0u; i < n; i++) {
        const u32 to = (u32)m + i - ea;

        check("edge-memory", k | (i << 16), m[i],
              (st != 0u && align + past == 0u && to < 8u) ? k_new[to] : was[i]);
    }
}

/*
 * Where the RAM ends: the first word above the stack that is refused. A
 * board's is no round number.
 */
static u32 ram_end(void)
{
    const u32 seen = spe_align_seen[0];
    u32 at = (u32)__builtin_frame_address(0) & ~3u;

    for (;; at += 4u) {
        (void)*(const volatile u32 *)at;
        if (spe_align_seen[0] != seen) {
            return spe_align_seen[2]; /* DEAR: an lwzu refused leaves `at` */
        }
    }
}

/*
 * At every offset, and at each byte short of the RAM's end; the one
 * that is a doubleword's own first, twice, so that what is refused after
 * it is refused by a block. Nothing is written at the RAM's end, where a
 * stack begins: its last eight bytes are only read.
 */
static void check_edges(void)
{
    const u32 end = ram_end();

    for (u32 st = 0u; st < 2u; st++) {
        for (u32 f = 0u; f < 8u; f++) {
            for (u32 o = 0u; o < 10u; o++) {
                box_fill();
                edge(f, st, (u32)box + 24u + ((o < 2u) ? 0u : o - 2u), 0u);
            }
            for (u32 o = st; o < 8u; o++) {
                edge(f, st, end - 8u + o, end);
            }
        }
    }
}

int main(void)
{
    for (u32 i = 0u; i < 4u * N; i++) {
        ring[i] = half();
        taps[i] = half();
        x16[i] = half();
        w16[i] = half();
    }
    /* -1 - i squared over itself: the word that wraps, and saturates. */
    x16[0] = x16[1] = w16[0] = w16[1] = (s16)0x8000;
    for (u32 i = 0u; i < 2u * N; i++) {
        wa[i] = (s32)rnd();
        wb[i] = (s32)rnd();
        rev_in[i] = 0x5EED0000u + i;
    }
    wa[3] = wb[3] = (s32)0x80000000u;
    for (u32 i = 0u; i < 32u * N; i++) {
        rgbx[i] = (u8)((i < 300u) ? rnd() % (ABOVE + 1u) : rnd() >> 24);
    }
    rgbx[299] = 254u;
    for (u32 i = 0u; i < W * 12u; i++) {
        picture[i] = (u8)(rnd() >> 24);
    }
    /* The block is the picture's at 7 of its places, a little changed. */
    for (u32 i = 0u; i < 64u; i++) {
        block[i] = (u8)(picture[(1u + i / 8u) * W + 11u + i % 8u] ^ (i % 3u));
    }
    spe_enable();
    spe_align_on();
    s2_program_on();

    run();
    check_all();
    for (u32 it = 1u; it < ITERATIONS; it++) {
        run();
    }
    check_all();
    check("no-trap", 0u, spe_align_seen[0], 0u);
    check_modes();
    check_edges();

    ps_("SPE2DSP-END checks=");
    phex(g_checks);
    ps_(" fails=");
    phex(g_fail);
    pc_('\n');
    return (int)g_fail;
}
