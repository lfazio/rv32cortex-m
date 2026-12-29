/* SPDX-License-Identifier: Apache-2.0 */
/*
 * spedsp.c - the rest of the SPE, as DSP code uses it, checked and timed.
 *
 * spebench's six kernels use the SPE that was translated first; this is
 * the half that stayed in ppc_ir_spe until it was lowered too: the
 * guarded multiply-accumulates, the word multiplies' fractional and
 * saturating forms, the accumulate-and-saturate, the halfword loads and
 * word stores, the divides and brinc. Eight kernels in
 * spedsp_kernels.S use them as DSP code does -- a Q15 FIR into the
 * 64-bit accumulator, the guarded integer forms as an energy, a Q31
 * gain with a saturating running sum, a word MAC, a Q31 dot product in
 * 64 bits, a Q15 scaling unpacked and packed by halfwords, an FFT's
 * bit-reversed reorder, and a division at its corners.
 *
 * **Each is checked against C written from the SPE Programming
 * Environments Manual** (SPEPEM, Rev. 0, docs/nxp), the second reading
 * the interpreter -- written from the e200z759n3 manual's chapter 6 --
 * had not had. Where the two disagree the core's manual is followed,
 * as the emulator does, and the reference says so (docs/frontend/
 * ppc.md): -1.0 times -1.0 in a guarded fractional form is +1.0 (SPEPEM's
 * x-sf leaves 32 bits and sign-extends them: -1.0), and evmwssfaa
 * saturates its 64-bit sum and sets OV for it (SPEPEM: neither). The
 * inputs carry those extremes.
 *
 * Checked after the first iteration and after the last, then the
 * alignment of the word and halfword forms, as spebench checks the
 * doubleword ones.
 */

typedef unsigned int u32;
typedef int s32;
typedef unsigned long long u64;
typedef long long s64;
typedef short s16;
typedef unsigned short u16;

#ifndef ITERATIONS
#define ITERATIONS 1000
#endif

#define UART (*(volatile unsigned char *)0x10000000u)
#define N 64u /* words of two halfwords, or doubleword pairs */

#define SOVH 0x80000000u
#define OVH 0x40000000u
#define SOV 0x00008000u
#define OV 0x00004000u
#define ESR_ST 0x00800000u
#define ESR_SPE 0x00000080u

void spe_enable(void);
u32 spe_spefscr(void);
void spe_spefscr_set(u32 v);
void spe_align_on(void);
extern volatile u32 spe_align_seen[4];

void dsp_fir(const s16 *x, const s16 *h, const s16 *g, u32 taps, s64 *out);
void dsp_energy(const s16 *x, const s16 *h, u32 n, s64 *out);
void dsp_gain(s32 *y, const s32 *x, const s32 *g, u32 pairs, s32 sum[2]);
void dsp_mac32(const s32 *a, const s32 *b, u32 pairs, s32 out[2]);
void dsp_dotq31(const s32 *a, const s32 *b, u32 pairs, s64 *out);
void dsp_scale16(s16 *y, const s16 *x, u32 pairs, const s32 *gain, const s16 *bias);
void dsp_bitrev(u32 *y, const u32 *x, u32 n, u32 mask);
void dsp_div(s32 *q, const s32 *a, const s32 *b, u32 pairs);
void dsp_lwhe_at(const void *p, u32 out[2]);
void dsp_lhhe_at(const void *p, u32 out[2]);
void dsp_stwwe_at(void *p, const u32 v[2]);
void dsp_stwho_at(void *p, const u32 v[2]);
extern char dsp_lwhe_pc[], dsp_lhhe_pc[], dsp_stwwe_pc[], dsp_stwho_pc[];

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

static void check64(const char *name, u32 i, s64 got, s64 want)
{
    check(name, i, (u32)((u64)got >> 32), (u32)((u64)want >> 32));
    check(name, i, (u32)(u64)got, (u32)(u64)want);
}

static s16 x16[2u * N] __attribute__((aligned(8)));
static s16 h16[2u * N] __attribute__((aligned(8)));
static s16 g16[2u * N] __attribute__((aligned(8)));
static s16 y16[2u * N] __attribute__((aligned(8)));
static s32 wa[2u * N] __attribute__((aligned(8)));
static s32 wb[2u * N] __attribute__((aligned(8)));
static s32 wy[2u * N] __attribute__((aligned(8)));
static u32 perm[N] __attribute__((aligned(8)));
static u32 bitrev_in[N] __attribute__((aligned(8)));
static s32 lanes[2] __attribute__((aligned(8)));
static s64 q64 __attribute__((aligned(8)));
static s32 gain __attribute__((aligned(8))) = 0x00012345;
static s16 bias __attribute__((aligned(8))) = -77;

static u32 g_seed = 0x6D2B79F5u;

static u32 rnd(void)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed;
}

/* Mostly small, one in eight an extreme: -1.0 squared needs both. */
static s16 q15(void)
{
    const u32 r = rnd();

    switch (r & 7u) {
    case 0u:
        return (s16)0x8000;
    case 1u:
        return 0x7FFF;
    default:
        return (s16)(r >> 20);
    }
}

static s32 word(void)
{
    const u32 r = rnd();

    switch (r & 7u) {
    case 0u:
        return (s32)0x80000000u;
    case 1u:
        return 0x7FFFFFFF;
    case 2u:
        return (s32)(r >> 8) - 0x00800000; /* small */
    default:
        return (s32)rnd();
    }
}

/* ---- the references, from SPEPEM's pages --------------------------- */

/*
 * x-sf on two halfwords, as the guarded forms use it: SPEPEM's
 * "temp0:31 <- rA32:47 x-sf rB32:47; temp0:63 <- EXTS(temp0:31)" makes
 * 0x8000 squared -1.0; the e200z759n3 manual's "EXTS(prod0:31 || 0)"
 * keeps the guard bit, +1.0. The core's manual is followed.
 */
static s64 gsf(s16 a, s16 b)
{
    return (s64)((s32)a * (s32)b) * 2;
}

static void ref_fir(s64 *out)
{
    s64 acc = 0;

    for (u32 k = 0u; k < 2u * N; k++) {
        acc += gsf(x16[k], h16[k]);
        acc -= gsf(x16[k], g16[k]);
    }
    *out = acc;
}

/* evmh<e|o>g<umi|smi><aa|an>: EXTZ or EXTS of the 32-bit product. */
static void ref_energy(s64 *out)
{
    u64 acc = 0u;

    for (u32 k = 0u; k < 2u * N; k++) {
        const u32 xu = (u16)x16[k];
        const u32 hu = (u16)h16[k];

        acc += (u64)(xu * xu);
        acc -= (u64)(hu * hu);
        acc += (u64)(s64)((s32)x16[k] * (s32)h16[k]);
        acc -= (u64)(s64)((s32)h16[k] * (s32)h16[k]);
    }
    *out = (s64)acc;
}

/* SATURATE(ov, temp31, 0x80000000, 0x7fffffff, temp32:63) of a 64-bit sum */
static s32 sat32(s64 v, u32 *ov)
{
    if (v > 0x7FFFFFFF) {
        *ov = 1u;
        return 0x7FFFFFFF;
    }
    if (v < -0x7FFFFFFF - 1) {
        *ov = 1u;
        return (s32)0x80000000u;
    }
    *ov = 0u;
    return (s32)v;
}

/* evmwhssf: temp0:31 of the fractional product, 0x7FFFFFFF for -1.0^2 */
static s32 whssf(s32 a, s32 b, u32 *mov)
{
    *mov = a == (s32)0x80000000u && b == (s32)0x80000000u;
    if (*mov) {
        return 0x7FFFFFFF;
    }
    return (s32)(((u64)((s64)a * b) << 1) >> 32);
}

/*
 * dsp_gain: y, the last ACC, and SPEFSCR's overflow bits -- OVH and OV
 * the last evaddssiaaw's, SOVH and SOV every movh, movl, ovh and ovl.
 */
static void ref_gain(s32 y[], s32 sum[2], u32 *fscr)
{
    s32 acc[2] = {0, 0};
    u32 f = 0u;

    for (u32 i = 0u; i < N; i++) {
        for (u32 l = 0u; l < 2u; l++) {
            u32 mov;
            u32 ov;

            y[2u * i + l] = whssf(wa[2u * i + l], wb[2u * i + l], &mov);
            f |= mov ? (l == 0u ? SOVH : SOV) : 0u;
            acc[l] = sat32((s64)acc[l] + y[2u * i + l], &ov);
            f |= ov ? (l == 0u ? SOVH : SOV) : 0u;
            f = (f & ~(l == 0u ? OVH : OV)) | (ov ? (l == 0u ? OVH : OV) : 0u);
        }
    }
    sum[0] = acc[0];
    sum[1] = acc[1];
    *fscr = f;
}

/* evmwlssiaaw: EXTS(ACC) + EXTS(the product's low word), saturated */
static void ref_mac32(s32 out[2])
{
    s32 acc[2] = {0, 0};

    for (u32 i = 0u; i < N; i++) {
        for (u32 l = 0u; l < 2u; l++) {
            u32 ov;
            const s32 p = (s32)((u32)wa[2u * i + l] * (u32)wb[2u * i + l]);

            acc[l] = sat32((s64)acc[l] + p, &ov);
        }
    }
    out[0] = acc[0];
    out[1] = acc[1];
}

/*
 * evmwssfaa: the 64-bit fractional product, 0x7FFF_FFFF_FFFF_FFFF for
 * -1.0 squared; then the core's manual's SATURATE_ACC of the 64-bit sum
 * (SPEPEM: "There is no saturation on the addition"). Low word first,
 * then the high word, as the kernel does.
 */
static s64 sat64_add(s64 a, s64 b)
{
    const u64 r = (u64)a + (u64)b;

    if ((~((u64)a ^ (u64)b) & ((u64)a ^ r)) >> 63) {
        return a < 0 ? (s64)0x8000000000000000ull : (s64)0x7FFFFFFFFFFFFFFFull;
    }
    return (s64)r;
}

static s64 wsf(s32 a, s32 b)
{
    if (a == (s32)0x80000000u && b == (s32)0x80000000u) {
        return (s64)0x7FFFFFFFFFFFFFFFull;
    }
    return (s64)((u64)((s64)a * b) << 1);
}

static void ref_dotq31(s64 *out)
{
    s64 acc = 0;

    for (u32 i = 0u; i < N; i++) {
        acc = sat64_add(acc, wsf(wa[2u * i + 1u], wb[2u * i + 1u]));
        acc = sat64_add(acc, wsf(wa[2u * i], wb[2u * i]));
    }
    *out = acc;
}

/* evlwhos, evmwlumi's low word, evsrwis 15, + the splatted bias, the odd
 * halfword stored back (evstwho) */
static s16 ref_scale(s16 x)
{
    const s32 p = (s32)((u32)(s32)x * (u32)gain);

    return (s16)(u16)(u32)((p >> 15) + (s32)bias);
}

/* bitreverse(1 + bitreverse(a | !mask)) & mask: i's log2 n bits reversed */
static u32 rev_index(u32 i, u32 bitsn)
{
    u32 r = 0u;

    for (u32 b = 0u; b < bitsn; b++) {
        r |= ((i >> b) & 1u) << (bitsn - 1u - b);
    }
    return r;
}

/* evdivws: the quotient, and its three corners with the overflow bit */
static s32 divws(s32 a, s32 b, u32 *ov)
{
    *ov = 1u;
    if (b == 0) {
        return a < 0 ? (s32)0x80000000u : 0x7FFFFFFF;
    }
    if (a == (s32)0x80000000u && b == -1) {
        return 0x7FFFFFFF;
    }
    *ov = 0u;
    return a / b;
}

/* ---- one pass, and its checks ---------------------------------------- */

static void run(void)
{
    dsp_fir(x16, h16, g16, 2u * N, &q64);
    dsp_energy(x16, h16, N, &q64);
    dsp_gain(wy, wa, wb, N, lanes);
    dsp_mac32(wa, wb, N, lanes);
    dsp_dotq31(wa, wb, N, &q64);
    dsp_scale16(y16, x16, N, &gain, &bias);
    dsp_bitrev(perm, bitrev_in, N, (N - 1u) << 2);
    dsp_div(wy, wa, wb, N);
}

static void check_all(void)
{
    s64 want64;
    s32 want[2];
    s32 ywant[2u * N];
    u32 fscr;

    dsp_fir(x16, h16, g16, 2u * N, &q64);
    ref_fir(&want64);
    check64("fir", 0u, q64, want64);

    dsp_energy(x16, h16, N, &q64);
    ref_energy(&want64);
    check64("energy", 0u, q64, want64);

    spe_spefscr_set(0u);
    dsp_gain(wy, wa, wb, N, lanes);
    ref_gain(ywant, want, &fscr);
    for (u32 i = 0u; i < 2u * N; i++) {
        check("gain", i, (u32)wy[i], (u32)ywant[i]);
    }
    check("gain-sum-hi", 0u, (u32)lanes[0], (u32)want[0]);
    check("gain-sum-lo", 0u, (u32)lanes[1], (u32)want[1]);
    check("gain-spefscr", 0u, spe_spefscr() & (SOVH | OVH | SOV | OV), fscr);

    dsp_mac32(wa, wb, N, lanes);
    ref_mac32(want);
    check("mac32-hi", 0u, (u32)lanes[0], (u32)want[0]);
    check("mac32-lo", 0u, (u32)lanes[1], (u32)want[1]);

    dsp_dotq31(wa, wb, N, &q64);
    ref_dotq31(&want64);
    check64("dotq31", 0u, q64, want64);

    dsp_scale16(y16, x16, N, &gain, &bias);
    for (u32 k = 0u; k < 2u * N; k++) {
        check("scale16", k, (u32)(u16)y16[k], (u32)(u16)ref_scale(x16[k]));
    }

    dsp_bitrev(perm, bitrev_in, N, (N - 1u) << 2);
    for (u32 i = 0u; i < N; i++) {
        check("bitrev", i, perm[i], bitrev_in[rev_index(i, 6u)]);
    }

    spe_spefscr_set(0u);
    dsp_div(wy, wa, wb, N);
    fscr = 0u;
    for (u32 i = 0u; i < N; i++) {
        for (u32 l = 0u; l < 2u; l++) {
            u32 ov;

            check("div", 2u * i + l, (u32)wy[2u * i + l],
                  (u32)divws(wa[2u * i + l], wb[2u * i + l], &ov));
            fscr |= ov ? (l == 0u ? SOVH : SOV) : 0u;
            if (i == N - 1u) {
                fscr |= ov ? (l == 0u ? OVH : OV) : 0u;
            }
        }
    }
    check("div-spefscr", 0u, spe_spefscr() & (SOVH | OVH | SOV | OV), fscr);
}

/*
 * Alignment: each form run aligned first, so translated, and right; then
 * off by 2 and 1 (the halfword splat by 1): one alignment interrupt
 * with SRR0 at the access, DEAR its address, ESR[SPE] (and [ST]), the
 * register and the bytes as they were.
 */
static u32 g_buf[8] __attribute__((aligned(8)));

#if !PPC_SPE2
static void taken(const char *name, u32 k, const void *pc, const void *ea, u32 esr)
{
    check(name, k, spe_align_seen[0], 1u);
    check(name, k, spe_align_seen[1], (u32)pc);
    check(name, k, spe_align_seen[2], (u32)ea);
    check(name, k, spe_align_seen[3], esr);
}
#else
static u32 be16(const char *p)
{
    return ((u32)(unsigned char)p[0] << 8) | (unsigned char)p[1];
}
#endif

static void check_align(void)
{
    static const u32 off[2] = {2u, 1u};
    const u32 v[2] __attribute__((aligned(8))) = {0x01234567u, 0x89ABCDEFu};
    u32 out[2] __attribute__((aligned(8)));

    spe_align_on();
    for (u32 i = 0u; i < 8u; i++) {
        g_buf[i] = 0xA5A50000u + i;
    }
    for (u32 k = 0u; k < 4u; k++) { /* translated, and right, aligned */
        dsp_lwhe_at(&g_buf[2], out);
        check("align-lwhe-ok", k, out[0] ^ out[1],
              (g_buf[2] & 0xFFFF0000u) ^ (g_buf[2] << 16));
        dsp_lhhe_at(&g_buf[3], out);
        check("align-lhhe-ok", k, out[0], g_buf[3] & 0xFFFF0000u);
    }
    for (u32 k = 0u; k < 4u; k++) {
        dsp_stwwe_at(&g_buf[6], v);
        dsp_stwho_at(&g_buf[7], v);
    }
    check("align-stwwe-ok", 0u, g_buf[6], v[0]);
    check("align-stwho-ok", 0u, g_buf[7], (v[0] << 16) | (v[1] & 0xFFFFu));

    for (u32 i = 0u; i < 8u; i++) {
        g_buf[i] = 0xA5A50000u + i;
    }
#if PPC_SPE2
    /* The e200z760n3 refuses no word or halfword form (6.2.10.2). */
    for (u32 k = 0u; k < 2u; k++) {
        const char *const p = (const char *)&g_buf[2] + off[k];
        char *const q = (char *)&g_buf[4] + off[k];

        spe_align_seen[0] = 0u;
        dsp_lwhe_at(p, out);
        check("odd-lwhe-high", k, out[0], be16(p) << 16);
        check("odd-lwhe-low", k, out[1], be16(p + 2) << 16);
        dsp_stwwe_at(q, v);
        check("odd-stwwe", k, (be16(q) << 16) | be16(q + 2), v[0]);
        dsp_stwho_at(q, v);
        check("odd-stwho", k, (be16(q) << 16) | be16(q + 2),
              (v[0] << 16) | (v[1] & 0xFFFFu));
        check("odd-taken", k, spe_align_seen[0], 0u);
        g_buf[4] = 0xA5A50004u;
        g_buf[5] = 0xA5A50005u;
    }
    dsp_lhhe_at((const char *)&g_buf[3] + 1, out);
    check("odd-lhhe", 0u, out[0], be16((const char *)&g_buf[3] + 1) << 16);
    check("odd-lhhe-low", 0u, out[1], out[0]);
    check("odd-taken", 2u, spe_align_seen[0], 0u);
#else
    for (u32 k = 0u; k < 2u; k++) {
        const char *const p = (const char *)&g_buf[2] + off[k];
        char *const q = (char *)&g_buf[4] + off[k];

        spe_align_seen[0] = 0u;
        dsp_lwhe_at(p, out);
        taken("align-lwhe", k, dsp_lwhe_pc, p, ESR_SPE);
        check("align-lwhe-kept", k, out[0] & out[1], 0xFFFFFFFFu);

        spe_align_seen[0] = 0u;
        dsp_stwwe_at(q, v);
        taken("align-stwwe", k, dsp_stwwe_pc, q, ESR_SPE | ESR_ST);

        spe_align_seen[0] = 0u;
        dsp_stwho_at(q, v);
        taken("align-stwho", k, dsp_stwho_pc, q, ESR_SPE | ESR_ST);
    }
    spe_align_seen[0] = 0u;
    dsp_lhhe_at((const char *)&g_buf[3] + 1, out);
    taken("align-lhhe", 0u, dsp_lhhe_pc, (const char *)&g_buf[3] + 1, ESR_SPE);
    check("align-lhhe-kept", 0u, out[0] & out[1], 0xFFFFFFFFu);
#endif
    for (u32 i = 0u; i < 8u; i++) {
        check("align-nothing", i, g_buf[i], 0xA5A50000u + i);
    }
}

int main(void)
{
    for (u32 k = 0u; k < 2u * N; k++) {
        x16[k] = q15();
        h16[k] = q15();
        g16[k] = q15();
    }
    for (u32 i = 0u; i < 2u * N; i++) {
        wa[i] = word();
        wb[i] = word();
        if ((i % 11u) == 3u) {
            wb[i] = 0; /* a divisor of zero, and -1.0 times it */
        } else if ((i % 13u) == 5u) {
            wa[i] = (s32)0x80000000u; /* the divide's overflow */
            wb[i] = -1;
        } else if ((i % 7u) == 2u) {
            wa[i] = (s32)0x80000000u; /* -1.0 squared */
            wb[i] = (s32)0x80000000u;
        }
    }
    for (u32 i = 0u; i < N; i++) {
        bitrev_in[i] = 0x5EED0000u + i;
    }
    spe_enable();

    check_all();
    for (u32 it = 0u; it < ITERATIONS; it++) {
        run();
    }
    check_all();
    check_align();

    ps_("SPEDSP-END checks=");
    phex(g_checks);
    ps_(" fails=");
    phex(g_fail);
    pc_('\n');
    return (int)g_fail;
}
