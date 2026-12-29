/* SPDX-License-Identifier: Apache-2.0 */
/*
 * spebench.c - the SPE, as DSP code uses it, checked and timed.
 *
 * Six kernels in spe_kernels.S, the shapes an e200's SPE is bought for:
 * a Q15 dot product through the saturating fractional multiply-
 * accumulates, a word add and a compare-and-select max through the
 * indexed loads and stores, a mix of shifts, a rotate, logic and a
 * splat, a 64-bit integer dot product in ACC, and a normalisation by
 * the count of leading sign bits. No compiler here emits them (GCC
 * dropped SPE in 9; clang's is the scalar FP), so this is the program
 * that says which SPE instructions are worth translating.
 *
 * **Each is checked against C written from the manual's pages**, not
 * from ppc_spe.c: the fractional products' saturation on 0x8000 times
 * 0x8000, the accumulation saturating at every step, the even halfwords
 * before the odd, and SPEFSCR's overflow and sticky bits after the Q15
 * product. The inputs carry the extremes that saturate. Checked after
 * the first iteration and after the last: the first runs partly
 * interpreted, the last translated (a check after the mechanism arms).
 *
 * ITERATIONS times the six, for a figure: about 3,200 SPE-heavy
 * instructions an iteration.
 */

typedef unsigned int u32;
typedef int s32;
typedef unsigned long long u64;
typedef long long s64;
typedef short s16;

#ifndef ITERATIONS
#define ITERATIONS 1000
#endif

#define UART (*(volatile unsigned char *)0x10000000u)
#define N 64u /* groups of four halfwords, or pairs of words */

#define SOVH 0x80000000u
#define OVH 0x40000000u
#define SOV 0x00008000u
#define OV 0x00004000u

void spe_enable(void);
u32 spe_spefscr(void);
void spe_spefscr_set(u32 v);
void spe_dot16(const s16 *a, const s16 *b, u32 groups, s32 out[2]);
void spe_vadd(u32 *d, const u32 *a, const u32 *b, u32 pairs);
void spe_vmax(s32 *d, const s32 *a, const s32 *b, u32 pairs);
void spe_mix(u32 *d, const u32 *a, u32 pairs);
void spe_dot32(const s32 *a, const s32 *b, u32 pairs, s64 *out);
void spe_norm(s32 *y, s32 *s, const s32 *x, u32 pairs);
void spe_lazy_on(void);
void spe_disable(void);
extern volatile u32 spe_traps;
void spe_align_on(void);
void spe_ldd_at(const void *p, u32 out[2]);
void spe_std_at(void *p, const u32 v[2]);
extern volatile u32 spe_align_seen[4];
extern const char spe_ldd_pc[], spe_std_pc[];

static void pc_(char c)
{
    UART = (unsigned char)c;
}
static void ps_(const char *s)
{
    while (*s) {
        pc_(*s++);
    }
}
static void phex(u32 v)
{
    for (int i = 28; i >= 0; i -= 4) {
        pc_("0123456789abcdef"[(v >> i) & 0xFu]);
    }
}

static u32 g_checks, g_fail;

static void check(const char *name, u32 i, u32 got, u32 want)
{
    g_checks++;
    if (got != want) {
        g_fail++;
        if (g_fail <= 20u) {
            ps_("FAIL ");
            ps_(name);
            pc_('[');
            phex(i);
            ps_("] got ");
            phex(got);
            ps_(" want ");
            phex(want);
            pc_('\n');
        }
    }
}

static s16 h_a[4u * N] __attribute__((aligned(8)));
static s16 h_b[4u * N] __attribute__((aligned(8)));
static s32 w_a[2u * N] __attribute__((aligned(8)));
static s32 w_b[2u * N] __attribute__((aligned(8)));
static u32 w_d[2u * N] __attribute__((aligned(8)));
static s32 w_s[2u * N] __attribute__((aligned(8)));
static s32 q_out[2] __attribute__((aligned(8)));
static s64 q64 __attribute__((aligned(8)));

static u32 g_seed = 0x2545F491u;

static u32 rnd(void)
{
    g_seed = g_seed * 1664525u + 1013904223u;
    return g_seed;
}

/* Mostly small, one in eight an extreme: the saturations need both. */
static s16 q15(void)
{
    const u32 r = rnd();

    switch ((r >> 28) & 7u) {
    case 0:
        return (s16)0x8000;
    case 1:
        return (s16)0x7FFF;
    default:
        return (s16)((s32)(r & 0x3FFFu) - 0x2000);
    }
}

static s32 word(void)
{
    const u32 r = rnd();

    switch ((r >> 29) & 7u) {
    case 0:
        return (s32)0x80000000u;
    case 1:
        return 0;
    case 2:
        return -1;
    case 3:
        return (s32)(r & 0xFFu); /* many leading zeros */
    default:
        return (s32)(r ^ (r << 7));
    }
}

/* ---- the references, from the pages ------------------------------- */

/* A fractional Q15 product: 0x8000 by 0x8000 saturates, else doubled. */
static s32 mul_sf(s16 a, s16 b, u32 *sat)
{
    if (a == (s16)0x8000 && b == (s16)0x8000) {
        *sat = 1u;
        return 0x7FFFFFFF;
    }
    return (s32)a * (s32)b * 2;
}

static s32 add_sat(s32 acc, s32 p, u32 *ov)
{
    const s64 v = (s64)acc + (s64)p;

    if (v > 0x7FFFFFFFLL) {
        *ov = 1u;
        return 0x7FFFFFFF;
    }
    if (v < -0x80000000LL) {
        *ov = 1u;
        return (s32)0x80000000u;
    }
    return (s32)v;
}

/*
 * evmhessfaaw then evmhossfaaw, a group at a time: the even halfwords
 * (each word's upper) then the odd, into the high lane from a[4g] and
 * a[4g+1] and the low from a[4g+2] and a[4g+3]. Each instruction sets
 * OVH and OV to its own overflows and ORs them into SOVH and SOV.
 */
static void ref_dot16(s32 out[2], u32 *fscr)
{
    s32 hi = 0, lo = 0;
    u32 f = 0u;

    for (u32 g = 0u; g < N; g++) {
        for (u32 odd = 0u; odd < 2u; odd++) {
            u32 sh = 0u, sl = 0u, oh = 0u, ol = 0u;
            const s32 ph = mul_sf(h_a[4u * g + odd], h_b[4u * g + odd], &sh);
            const s32 pl = mul_sf(h_a[4u * g + 2u + odd], h_b[4u * g + 2u + odd], &sl);

            hi = add_sat(hi, ph, &oh);
            lo = add_sat(lo, pl, &ol);
            f &= ~(OVH | OV);
            if ((sh | oh) != 0u) {
                f |= OVH | SOVH;
            }
            if ((sl | ol) != 0u) {
                f |= OV | SOV;
            }
        }
    }
    out[0] = hi;
    out[1] = lo;
    *fscr = f;
}

static u32 rotl(u32 v, u32 n)
{
    return (v << n) | (v >> (32u - n));
}

/* The count of leading bits equal to the sign bit, the sign bit too. */
static u32 sign_bits(s32 x)
{
    u32 v = (x < 0) ? ~(u32)x : (u32)x;
    u32 n = 0u;

    while (n < 32u && (v & 0x80000000u) == 0u) {
        v <<= 1;
        n++;
    }
    return n;
}

/* ---- one pass of the six, and its checks ---------------------------- */

static void run(void)
{
    spe_dot16(h_a, h_b, N, q_out);
    spe_vadd(w_d, (const u32 *)w_a, (const u32 *)w_b, N);
    spe_vmax(w_s, w_a, w_b, N);
    spe_mix(w_d, (const u32 *)w_a, N);
    spe_dot32(w_a, w_b, N, &q64);
    spe_norm((s32 *)w_d, w_s, w_a, N);
}

static void check_all(void)
{
    s32 want[2];
    u32 fscr;

    /* dot16 alone touches SPEFSCR: cleared, run, read */
    spe_spefscr_set(0u);
    spe_dot16(h_a, h_b, N, q_out);
    ref_dot16(want, &fscr);
    check("dot16-hi", 0u, (u32)q_out[0], (u32)want[0]);
    check("dot16-lo", 0u, (u32)q_out[1], (u32)want[1]);
    check("dot16-spefscr", 0u, spe_spefscr() & (SOVH | OVH | SOV | OV), fscr);

    spe_vadd(w_d, (const u32 *)w_a, (const u32 *)w_b, N);
    for (u32 i = 0u; i < 2u * N; i++) {
        check("vadd", i, w_d[i], (u32)w_a[i] + (u32)w_b[i]);
    }
    spe_vmax(w_s, w_a, w_b, N);
    for (u32 i = 0u; i < 2u * N; i++) {
        check("vmax", i, (u32)w_s[i], (u32)(w_a[i] > w_b[i] ? w_a[i] : w_b[i]));
    }
    spe_mix(w_d, (const u32 *)w_a, N);
    for (u32 i = 0u; i < 2u * N; i++) {
        const u32 a = (u32)w_a[i];

        check("mix", i, w_d[i], ((u32)(w_a[i] >> 3) ^ (a << 5)) + (rotl(a, 7u) & (u32)-9));
    }
    {
        u64 sum = 0u;

        for (u32 i = 0u; i < 2u * N; i++) {
            sum += (u64)((s64)w_a[i] * (s64)w_b[i]);
        }
        spe_dot32(w_a, w_b, N, &q64);
        check("dot32-hi", 0u, (u32)((u64)q64 >> 32), (u32)(sum >> 32));
        check("dot32-lo", 0u, (u32)(u64)q64, (u32)sum);
    }
    spe_norm((s32 *)w_d, w_s, w_a, N);
    for (u32 i = 0u; i < 2u * N; i++) {
        const u32 s = sign_bits(w_a[i]) - 1u;

        check("norm-shift", i, (u32)w_s[i], s);
        check("norm", i, w_d[i], (u32)w_a[i] << s);
    }
}

/*
 * MSR[SPE] off, then a kernel translated with it on: its first SPE
 * instruction takes SPE unavailable once, the handler turns SPE on, and
 * the kernel completes -- three times, so the off and on translations
 * are each found again.
 */
static void check_lazy(void)
{
    spe_lazy_on();
    for (u32 round = 0u; round < 3u; round++) {
        spe_traps = 0u;
        spe_disable();
        spe_vadd(w_d, (const u32 *)w_a, (const u32 *)w_b, N);
        check("lazy-traps", round, spe_traps, 1u);
        for (u32 i = 0u; i < 2u * N; i++) {
            check("lazy-vadd", i, w_d[i], (u32)w_a[i] + (u32)w_b[i]);
        }
    }
}

/*
 * Alignment, under translation: each kernel is run aligned first, then
 * off by 4, 2 and 1. A misaligned one is one alignment interrupt with
 * SRR0 at the access, DEAR its address and ESR[SPE] (and [ST] for the
 * store), the load's register as it was and the store's bytes too.
 *
 * The e200z760n3 refuses a doubleword only off a word's boundary
 * (6.2.10.2), so there the first of the three is an access like another.
 */
#define ESR_ST 0x00800000u
#define ESR_SPE 0x00000080u

static u32 g_buf[8] __attribute__((aligned(8)));

static void check_align(void)
{
    static const u32 off[3] = {4u, 2u, 1u};
    const u32 v[2] __attribute__((aligned(8))) = {0x01234567u, 0x89ABCDEFu};
    u32 out[2] __attribute__((aligned(8)));

    spe_align_on();
    for (u32 i = 0u; i < 8u; i++) {
        g_buf[i] = 0xA5A50000u + i;
    }
    for (u32 k = 0u; k < 4u; k++) { /* translated, and right, aligned */
        spe_ldd_at(&g_buf[2], out);
        check("align-ldd-ok", k, out[0] ^ out[1], g_buf[2] ^ g_buf[3]);
        spe_std_at(&g_buf[6], v);
    }
    check("align-std-ok", 0u, g_buf[6] ^ g_buf[7], v[0] ^ v[1]);
    for (u32 i = 0u; i < 8u; i++) {
        g_buf[i] = 0xA5A50000u + i;
    }
    for (u32 k = 0u; k < 3u; k++) {
        const char *const p = (const char *)&g_buf[2] + off[k];

        spe_align_seen[0] = 0u;
        spe_ldd_at(p, out);
        if (PPC_SPE2 && (off[k] & 3u) == 0u) {
            char *const q = (char *)&g_buf[4] + off[k];

            check("word-ldd-taken", k, spe_align_seen[0], 0u);
            check("word-ldd-high", k, out[0], g_buf[3]);
            check("word-ldd-low", k, out[1], g_buf[4]);
            spe_std_at(q, v);
            check("word-std-taken", k, spe_align_seen[0], 0u);
            check("word-std-high", k, g_buf[5], v[0]);
            check("word-std-low", k, g_buf[6], v[1]);
            g_buf[5] = 0xA5A50005u;
            g_buf[6] = 0xA5A50006u;
            continue;
        }
        check("align-ldd-taken", k, spe_align_seen[0], 1u);
        check("align-ldd-srr0", k, spe_align_seen[1], (u32)spe_ldd_pc);
        check("align-ldd-dear", k, spe_align_seen[2], (u32)p);
        check("align-ldd-esr", k, spe_align_seen[3], ESR_SPE);
        check("align-ldd-kept", k, out[0] & out[1], 0xFFFFFFFFu);

        spe_align_seen[0] = 0u;
        spe_std_at((char *)&g_buf[4] + off[k], v);
        check("align-std-taken", k, spe_align_seen[0], 1u);
        check("align-std-srr0", k, spe_align_seen[1], (u32)spe_std_pc);
        check("align-std-dear", k, spe_align_seen[2], (u32)((char *)&g_buf[4] + off[k]));
        check("align-std-esr", k, spe_align_seen[3], ESR_SPE | ESR_ST);
    }
    for (u32 i = 0u; i < 8u; i++) {
        check("align-std-nothing", i, g_buf[i], 0xA5A50000u + i);
    }
}

int main(void)
{
    for (u32 i = 0u; i < 4u * N; i++) {
        h_a[i] = q15();
        h_b[i] = q15();
    }
    for (u32 i = 0u; i < 2u * N; i++) {
        w_a[i] = word();
        w_b[i] = word();
    }
    spe_enable();

    check_all();
    for (u32 it = 0u; it < ITERATIONS; it++) {
        run();
    }
    check_all();
    check_lazy();
    check_align();

    ps_("SPEBENCH-END checks=");
    phex(g_checks);
    ps_(" fails=");
    phex(g_fail);
    pc_('\n');
    return (int)g_fail;
}
